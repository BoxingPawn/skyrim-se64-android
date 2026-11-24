#!/usr/bin/env python3
"""Read-only inventory of XWM/WAV headers in a Skyrim v105 BSA Data tree.

Only format metadata is written. Candidate payloads are decoded in memory and
never extracted or copied. The implementation handles Bethesda v105 folder
record offsets (which include the file-name-table length) and LZ4F archive
compression.
"""
import argparse
import collections
import ctypes
import ctypes.util
import json
import os
import struct
import sys
import zlib
from pathlib import Path


class Lz4Frame:
    def __init__(self):
        libname = ctypes.util.find_library("lz4")
        if not libname:
            raise RuntimeError("liblz4 unavailable")
        self.lib = ctypes.CDLL(libname)
        self.lib.LZ4F_createDecompressionContext.argtypes = [ctypes.POINTER(ctypes.c_void_p), ctypes.c_uint]
        self.lib.LZ4F_createDecompressionContext.restype = ctypes.c_size_t
        self.lib.LZ4F_decompress.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_size_t), ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t), ctypes.c_void_p]
        self.lib.LZ4F_decompress.restype = ctypes.c_size_t
        self.lib.LZ4F_freeDecompressionContext.argtypes = [ctypes.c_void_p]
        self.lib.LZ4F_freeDecompressionContext.restype = ctypes.c_size_t
        self.lib.LZ4F_isError.argtypes = [ctypes.c_size_t]
        self.lib.LZ4F_isError.restype = ctypes.c_uint

    def decode(self, data, expected):
        if expected > 0x40000000:
            raise ValueError("uncompressed entry exceeds 1 GiB")
        src = ctypes.create_string_buffer(data)
        dst = ctypes.create_string_buffer(expected)
        ctx = ctypes.c_void_p()
        rc = self.lib.LZ4F_createDecompressionContext(ctypes.byref(ctx), 100)
        if self.lib.LZ4F_isError(rc):
            raise ValueError("LZ4F context creation failed")
        try:
            dst_n = ctypes.c_size_t(expected)
            src_n = ctypes.c_size_t(len(data))
            hint = self.lib.LZ4F_decompress(ctx, dst, ctypes.byref(dst_n), src,
                                            ctypes.byref(src_n), None)
            if self.lib.LZ4F_isError(hint):
                raise ValueError("LZ4F decompression failed")
            if hint != 0 or dst_n.value != expected or src_n.value != len(data):
                raise ValueError(f"incomplete LZ4F frame hint={hint} output={dst_n.value}/{expected} input={src_n.value}/{len(data)}")
            return dst.raw[:dst_n.value]
        finally:
            self.lib.LZ4F_freeDecompressionContext(ctx)


def read_archive(path, lz4, wanted_exts=None, visitor=None):
    with path.open("rb") as f:
        header = f.read(36)
        if len(header) != 36:
            raise ValueError("short header")
        magic, version, dir_off, flags, nfolders, nfiles, dir_name_len, file_name_len, file_flags = struct.unpack("<4s8I", header)
        if magic != b"BSA\0" or version not in (103, 104, 105):
            raise ValueError(f"unexpected BSA header/version {version}")
        if not (flags & 1 and flags & 2):
            raise ValueError("archive omits directory or file names")
        rec_size = 24 if version == 105 else 16
        f.seek(dir_off)
        folder_recs = []
        for _ in range(nfolders):
            raw = f.read(rec_size)
            if len(raw) != rec_size:
                raise ValueError("truncated folder-record table")
            if version == 105:
                _, count, _, off = struct.unpack("<QIIQ", raw)
                off -= file_name_len
            else:
                _, count, off = struct.unpack("<QII", raw)
            folder_recs.append((count, off))

        pos = dir_off + nfolders * rec_size
        entries = []
        for count, stored_off in folder_recs:
            if stored_off != pos:
                raise ValueError(f"folder block offset mismatch {stored_off} != {pos}")
            f.seek(pos)
            name_n = f.read(1)
            if not name_n:
                raise ValueError("missing directory name")
            name_n = name_n[0]
            folder_raw = f.read(name_n)
            if len(folder_raw) != name_n:
                raise ValueError("truncated directory name")
            folder = folder_raw.rstrip(b"\0").decode("utf-8", "replace").replace("/", "\\")
            pos += 1 + name_n
            for _ in range(count):
                f.seek(pos)
                row = f.read(16)
                if len(row) != 16:
                    raise ValueError("truncated file-record block")
                _, size_word, data_off = struct.unpack("<QII", row)
                entries.append((folder, size_word, data_off))
                pos += 16
        expected_dir_bytes = dir_name_len + nfolders + nfiles * 16
        actual_dir_bytes = pos - (dir_off + nfolders * rec_size)
        if len(entries) != nfiles or actual_dir_bytes != expected_dir_bytes:
            raise ValueError(f"directory-table totals mismatch parsed={len(entries)}/{nfiles}, bytes={actual_dir_bytes}/{expected_dir_bytes}")

        f.seek(pos)
        names = []
        consumed = 0
        for _ in range(nfiles):
            name = bytearray()
            while consumed < file_name_len:
                byte = f.read(1)
                if not byte:
                    raise ValueError("truncated filename table")
                consumed += 1
                if byte[0] == 0:
                    break
                name += byte
            else:
                raise ValueError("unterminated filename")
            names.append(bytes(name))
        padding = f.read(file_name_len - consumed)
        if len(padding) != file_name_len - consumed or any(padding):
            raise ValueError("unexpected nonzero or truncated filename-table padding")

        result = []
        compressed_default = bool(flags & 4)
        for (folder, size_word, data_off), name_raw in zip(entries, names):
            name = name_raw.decode("utf-8", "replace")
            ext = Path(name).suffix.lower()
            if ext not in (wanted_exts if wanted_exts is not None else (".xwm", ".wav")):
                continue
            file_size = size_word & 0x3fffffff
            is_compressed = compressed_default ^ bool(size_word & 0x40000000)
            f.seek(data_off)
            if flags & 0x100:
                prefix_n = f.read(1)
                if not prefix_n:
                    raise ValueError("truncated embedded file-name prefix")
                prefix_size = 1 + prefix_n[0]
                if prefix_size > file_size:
                    raise ValueError("embedded file-name exceeds recorded file size")
                f.seek(data_off + prefix_size)
                file_size -= prefix_size
            packed = f.read(file_size)
            if len(packed) != file_size:
                raise ValueError(f"truncated audio data at offset {data_off}")
            if is_compressed:
                if len(packed) < 4:
                    raise ValueError("short compressed audio entry")
                expected = struct.unpack_from("<I", packed)[0]
                body = packed[4:]
                if version == 105:
                    raw = lz4.decode(body, expected)
                else:
                    raw = zlib.decompress(body)
                    if len(raw) != expected:
                        raise ValueError(f"zlib length {len(raw)} != {expected}")
            else:
                raw = packed
            rel = (folder.rstrip("\\/") + "\\" + name).lstrip("\\")
            if visitor is None:
                result.append((rel, ext, raw))
            else:
                visitor(rel, ext, raw)
        return result, {"version": version, "folders": nfolders, "files": nfiles,
                        "archive_flags": flags, "file_flags": file_flags}


def parse_wave(raw):
    if len(raw) < 12 or raw[:4] != b"RIFF" or raw[8:12] not in (b"WAVE", b"XWMA"):
        raise ValueError("not RIFF/WAVE or RIFF/XWMA")
    end = min(len(raw), 8 + struct.unpack_from("<I", raw, 4)[0])
    p = 12
    chunks = {}
    while p + 8 <= end:
        tag = raw[p:p+4]
        size = struct.unpack_from("<I", raw, p+4)[0]
        start = p + 8
        stop = start + size
        if stop > len(raw) or stop > end + 1:
            raise ValueError("chunk extends beyond RIFF bounds")
        chunks.setdefault(tag.decode("ascii", "replace"), []).append((start, size))
        p = stop + (size & 1)
    fmt_rows = chunks.get("fmt ", [])
    if not fmt_rows:
        raise ValueError("missing fmt chunk")
    off, size = fmt_rows[0]
    fmt_size = size
    if size < 16:
        raise ValueError("short fmt chunk")
    tag, ch, rate, avg, align, bits = struct.unpack_from("<HHIIHH", raw, off)
    cbsize = struct.unpack_from("<H", raw, off+16)[0] if size >= 18 else 0
    if cbsize > max(0, size-18):
        raise ValueError("cbSize exceeds fmt chunk")
    dpds = []
    for off, size in chunks.get("dpds", []):
        if size % 4:
            raise ValueError("dpds byte size is not a multiple of DWORD")
        dpds.extend(struct.unpack_from("<" + "I"*(size//4), raw, off) if size else ())
    seek_rows = []
    for off, size in chunks.get("seek", []):
        if size % 4:
            seek_rows.append({"byte_size": size, "dword_count": None})
        else:
            seek_rows.append({"byte_size": size, "dword_count": size//4})
    data_chunks = chunks.get("data", [])
    data_sizes = [n for _, n in data_chunks]
    data_bytes = sum(data_sizes)
    return {"riff_form": raw[8:12].decode("ascii"),
            "tuple": [tag, ch, rate, avg, align, bits, cbsize],
            "fmt_size": fmt_size, "dpds_count": len(dpds),
            "dpds_last": dpds[-1] if dpds else None,
            "dpds_monotone": all(a <= b for a, b in zip(dpds, dpds[1:])),
            "dpds_equal_adjacent": sum(a == b for a, b in zip(dpds, dpds[1:])),
            "data_bytes": data_bytes,
            "data_packets": data_bytes // align if align else None,
            "data_remainder": data_bytes % align if align else None,
            "seek_chunks": seek_rows, "riff_bytes": len(raw),
            "_dpds_values": dpds,
            "_data_ranges": [[off, n] for off, n in data_chunks]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", required=True, type=Path)
    ap.add_argument("--output", required=True, type=Path)
    args = ap.parse_args()
    lz4 = Lz4Frame()
    bsa_files = sorted(args.data.rglob("*.bsa")) + sorted(args.data.rglob("*.BSA"))
    # Avoid duplicate names on case-insensitive filesystems.
    bsa_files = sorted(set(bsa_files))
    loose = [p for p in args.data.rglob("*") if p.is_file() and p.suffix.lower() in (".xwm", ".wav")]
    tuple_counts = collections.Counter()
    tuple_extension_counts = collections.Counter()
    detail_counts = collections.Counter()
    archives = []
    candidates = []
    errors = collections.Counter()
    total_audio = collections.Counter()
    for bsa in bsa_files:
        try:
            rows, meta = read_archive(bsa, lz4)
            archives.append({"name": bsa.name, **meta, "audio_files": len(rows)})
            for rel, ext, raw in rows:
                total_audio[ext] += 1
                try:
                    w = parse_wave(raw)
                    tup = tuple(w.pop("tuple"))
                    w.pop("_dpds_values", None)
                    w.pop("_data_ranges", None)
                    tuple_counts[tup] += 1
                    tuple_extension_counts[(tup, ext)] += 1
                    detail_counts[(tup, ext, w["dpds_count"], w["seek_chunks"][0]["dword_count"] if w["seek_chunks"] else 0)] += 1
                    candidate = "main" in rel.lower() or "title" in rel.lower()
                    if candidate:
                        candidates.append({"source": bsa.name, "path": rel, "ext": ext, "tuple": list(tup), **w})
                except Exception as e:
                    errors[(ext, str(e))] += 1
        except Exception as e:
            raise RuntimeError(f"archive inventory failed for {bsa.name}: {e}") from e
    loose_rows = []
    for p in loose:
        try:
            raw = p.read_bytes()
            ext = p.suffix.lower()
            total_audio[ext] += 1
            w = parse_wave(raw)
            tup = tuple(w.pop("tuple"))
            w.pop("_dpds_values", None)
            w.pop("_data_ranges", None)
            tuple_counts[tup] += 1
            tuple_extension_counts[(tup, ext)] += 1
            detail_counts[(tup, ext, w["dpds_count"], w["seek_chunks"][0]["dword_count"] if w["seek_chunks"] else 0)] += 1
            if "main" in str(p).lower() or "title" in str(p).lower():
                candidates.append({"source": "loose", "path": str(p.relative_to(args.data)), "ext": ext, "tuple": list(tup), **w})
            loose_rows.append({"path": str(p.relative_to(args.data)), "ext": ext, "tuple": list(tup), **w})
        except Exception as e:
            errors[(p.suffix.lower(), str(e))] += 1
    out = {
        "data_root": str(args.data),
        "bsa_count": len(bsa_files), "archives": archives,
        "loose_audio_count": len(loose), "loose_audio": loose_rows,
        "audio_occurrences": dict(total_audio),
        "format_tuples": [
            {"tuple": list(t), "files": n,
             "tag_hex": f"0x{t[0]:04x}",
             "extensions": {ext: count for (tt, ext), count in tuple_extension_counts.items() if tt == t}}
            for t, n in sorted(tuple_counts.items())],
        "tuple_detail_counts": [
            {"tuple": list(t), "extension": ext, "files": n,
             "dpds_packets": dpds, "seek_dwords": seek}
            for (t, ext, dpds, seek), n in sorted(detail_counts.items())],
        "main_title_candidates": candidates,
        "parse_errors": [{"extension": ext, "error": why, "count": n}
                         for (ext, why), n in errors.items()],
    }
    args.output.write_text(json.dumps(out, indent=2) + "\n")
    print(json.dumps({"archives": len(bsa_files), "audio_occurrences": dict(total_audio),
        "format_tuples": len(tuple_counts), "main_title_candidates": len(candidates),
        "errors": sum(errors.values()), "output": str(args.output)}))


if __name__ == "__main__":
    main()
