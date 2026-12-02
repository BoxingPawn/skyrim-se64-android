#!/usr/bin/env python3
"""Clean-room SE64 driver generator (Lazy APK mode — zero SkyrimSE.exe input).

Generates the complete driver-stage/ tree (baseline-driver.c, empty translated.c,
empty worker-locale.c, thunks.txt, nt_diag_names64.h, child-locale-driver.c) from
cleanroom_gog1179_meta.json (pure PE structural metadata + Win32/CRT API names).

Zero game instructions or data bytes enter any generated C file or compiled binary.
At runtime, all guest x86-64 code (including the cold prefix up to 0x140d02bd7 and
all post-prefix gameplay/redist code) is executed by libse64jit.so (or an optional
AOT bundle/NT library if installed).
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


class CleanRoomDataDir:
    def __init__(self, rva: int, size: int):
        self.VirtualAddress = rva
        self.Size = size


class CleanRoomOptHeader:
    def __init__(self, meta: dict):
        self.SizeOfImage = int(meta["size_of_image"])
        self.SizeOfStackReserve = int(meta["stack_reserve"])
        self.SizeOfStackCommit = int(meta["stack_commit"])
        exc = meta["exception_dir"]
        self.DATA_DIRECTORY = [None, None, None, CleanRoomDataDir(int(exc["rva"]), int(exc["size"]))]


class CleanRoomLoadConfigStruct:
    def __init__(self, cookie: int):
        self.SecurityCookie = cookie


class CleanRoomLoadConfig:
    def __init__(self, cookie: int):
        self.struct = CleanRoomLoadConfigStruct(cookie)


class CleanRoomPe:
    def __init__(self, meta: dict):
        self.OPTIONAL_HEADER = CleanRoomOptHeader(meta)
        self.DIRECTORY_ENTRY_LOAD_CONFIG = CleanRoomLoadConfig(int(meta["security_cookie"]))
        self.sections = []


class CleanRoomImage:
    """Drop-in structural Image view backed purely by cleanroom_*_meta.json."""

    def __init__(self, meta: dict):
        self.meta = meta
        self.sha256 = str(meta["sha256"])
        self.base = int(meta["base"])
        self.entry = int(meta["entry"])
        self.code = tuple((int(a), int(b)) for a, b in meta["code_ranges"])
        self.pe = CleanRoomPe(meta)
        self.data = b""
        self._imports_by_dll = []
        by_dll = {}
        for thunk_hex, dll, name, iat_hex in meta["imports"]:
            if dll not in by_dll:
                by_dll[dll] = []
                self._imports_by_dll.append({"dll": dll, "symbols": by_dll[dll]})
            by_dll[dll].append({"name": name, "iat": iat_hex, "thunk": thunk_hex})

    def imports(self):
        return self._imports_by_dll

    def unwind_ranges(self):
        return ()

    def read(self, addr: int, n: int) -> bytes:
        return b"\x00" * n

    def decode(self, addr: int):
        from capstone import x86

        class _Mem:
            base = x86.X86_REG_RIP
            disp = 0

        class _Op:
            type = x86.X86_OP_MEM
            mem = _Mem()

        class _Ins:
            address = addr
            size = 7
            mnemonic = "lea"
            operands = [None, _Op()]

        return _Ins()


def _write_cleanroom_prefix(meta: dict, stage: Path) -> None:
    """Emit clean-room baseline-driver.c + empty translated.c/declarations without SkyrimSE.exe."""
    sys.path.insert(0, str(HERE))
    import cpp_batch
    import crt_prefix
    import file_copy_prefix
    import heap_complete_prefix
    import ini_settings_prefix
    import memory_status_prefix
    import module_a_prefix
    import platform_file_prefix
    import string_character_prefix
    import string_pool_prefix
    import tls_cpp_prefix
    from lift import constant

    # Match ini_configuration_prefix.extend() limits before generating driver C.
    ini_settings_prefix.LIMIT = 8192
    string_character_prefix.TRACE_LIMIT = 16384
    # 1859 matches Se64GameBuilder.java's normalized source-file.bin size (zero game bytes).
    file_copy_prefix.SOURCE_BYTES = b"[General]\n" + b" " * (1859 - 10)
    string_pool_prefix.POOL = 0x142037000
    string_pool_prefix.LOCKS = 0x142037000
    memory_status_prefix.CTX = 0x142037000
    heap_complete_prefix.STATIC_HEAP = 0x142037000
    cpp_batch.OUTPUT_GLOBALS = ()
    cpp_batch.VTABLE_LEAVES = ()
    platform_file_prefix.ROOT_BYTES = b"\x00"
    platform_file_prefix.ROOT_META = {"atime_ns": 0, "mtime_ns": 0, "mode": 0o600}
    platform_file_prefix.ROOT_PATH = ""
    tls_cpp_prefix.DESCRIPTOR = {
        "raw_address": int(meta["tls"]["raw_address"]),
        "raw_size": int(meta["tls"]["raw_size"]),
        "zero_fill": int(meta["tls"]["zero_fill"]),
        "index_slot": int(meta["tls"]["index_slot"]),
        "index": 0,
    }
    bindings = [
        {"thunk": t, "dll": d, "name": n, "iat": i}
        for t, d, n, i in meta["imports"]
    ]
    enter_cs = [int(b["thunk"], 16) for b in bindings if b["name"] == "EnterCriticalSection"]
    if len(enter_cs) != 1:
        raise RuntimeError(f"Expected 1 EnterCriticalSection import, got {len(enter_cs)}")
    tls_cpp_prefix.BOUNDARY = enter_cs[0]

    class _DummyUc:
        def mem_map(self, *a, **k):
            pass

        def mem_write(self, *a, **k):
            pass

        def mem_protect(self, *a, **k):
            pass

        def mem_read(self, addr, sz):
            return b"\x00" * sz

        def hook_add(self, *a, **k):
            pass

    img = CleanRoomImage(meta)

    class _DummyFn:
        address = 0x14153C5D4
        instructions = {0: img.decode(0)}

    oracle = module_a_prefix.Oracle(img, _DummyUc(), bindings, [_DummyFn()])

    services = {
        "GetSystemTimeAsFileTime": 0,
        "GetCurrentThreadId": 1,
        "GetCurrentProcessId": 2,
        "QueryPerformanceCounter": 3,
        "QueryPerformanceFrequency": 4,
        "GetCurrentThread": 5,
    }
    startup_imports = {
        int(b["thunk"], 16): services[b["name"]]
        for b in bindings
        if b["name"] in services and b["dll"].lower() == "kernel32.dll"
    }
    dispatch = [f"case {constant(a)}:return se_startup_import(c,&p,{kind});" for a, kind in startup_imports.items()]
    dispatch += oracle.dispatch_lines()

    driver = (HERE / "crt_prefix_driver.c").read_text()
    constants = {
        "IMAGE_BASE": img.base,
        "ACQUIRE": crt_prefix.ACQUIRE,
        "RELEASE": crt_prefix.RELEASE,
        "ENABLE": crt_prefix.ENABLE,
        "OWNER": crt_prefix.OWNER,
    }
    driver = driver.replace("/* CONSTANTS */", "\n".join(f"#define {k} {constant(v)}" for k, v in constants.items()))
    # Android single-fixture continuation only reads globals[]/static_pages[] on startup;
    # keep 2 valid writable addresses so C array sizing is non-zero and valid.
    driver = driver.replace("/* GLOBALS */", ",".join(constant(a) for a in (crt_prefix.ENABLE & ~7, crt_prefix.OWNER)))
    driver = driver.replace("/* ROOTS */", constant(img.entry))
    driver = module_a_prefix.driver_extra(driver)
    # Clean-room Lazy mode: never overwrite user's ./Game/Skyrim.ccc with embedded bytes.
    import re as _re
    ccc_pat = _re.compile(
        r'if\(!native_ccc_ready\)\{int fd=open\("\./Game/Skyrim\.ccc",O_WRONLY\|O_CREAT\|O_EXCL\|O_NOFOLLOW\|O_CLOEXEC,0600\);.*?native_ccc_ready=1;\}',
        _re.S,
    )
    driver, ccc_n = ccc_pat.subn(
        lambda _: (
            'if(!native_ccc_ready){if(access("./Game/Skyrim.ccc",R_OK)!=0){'
            'fprintf(stderr,"cleanroom_ccc_missing path=./Game/Skyrim.ccc\\n");abort();}native_ccc_ready=1;}'
        ),
        driver,
        count=1,
    )
    if ccc_n != 1:
        raise RuntimeError(f"cleanroom_driver64: expected 1 Skyrim.ccc init block, replaced {ccc_n}")
    ccc_out_pat = _re.compile(
        r'\{uint8_t content\[sizeof\(original_ccc\)\];int fd=open\("\./Game/Skyrim\.ccc",O_RDONLY\|O_NOFOLLOW\|O_CLOEXEC\);.*?if\(fwrite\(content,1,sizeof\(content\),output\)!=sizeof\(content\)\)return 5;\}',
        _re.S,
    )
    driver, ccc_out_n = ccc_out_pat.subn(
        lambda _: '{uint8_t content[sizeof(original_ccc)]={0};if(fwrite(content,1,sizeof(content),output)!=sizeof(content))return 5;}',
        driver,
        count=1,
    )
    if ccc_out_n != 1:
        raise RuntimeError(f"cleanroom_driver64: expected 1 Skyrim.ccc output block, replaced {ccc_out_n}")
    driver = driver.replace("/* DISPATCH */", "\n".join(dispatch))
    driver = driver.replace("/* STATIC_IMAGE_PAGES */", constant(crt_prefix.ENABLE & ~0xFFF))
    budget = getattr(module_a_prefix, "instruction_budget", 32000000)
    driver = driver.replace("c.step_limit=4096;", f"c.step_limit={budget};")
    driver = driver.replace('#include "translated.c"', '#include "translated-declarations.h"', 1)

    stage.mkdir(parents=True, exist_ok=True)
    (stage / "translated.c").write_text("/* Clean-room Lazy driver: zero static lifted game bodies. */\n")
    (stage / "translated-declarations.h").write_text('#include "runtime.h"\n')
    (stage / "baseline-driver.c").write_text(driver)
    # 48-byte deterministic fixture placeholder required by prepare_pool_probe check
    (stage / "input.bin").write_bytes(b"\x00" * 48)

    for name in ("runtime.h", "thread64.h", "abi.h", "platform_posix.h", "crt.h", "win64.h"):
        (stage / name).write_bytes((HERE / name).read_bytes())
    for name in getattr(module_a_prefix, "support_files", ()):
        src = HERE / name
        if src.is_file():
            (stage / name).write_bytes(src.read_bytes())


def build_cleanroom_stage(meta_path: Path, stage: Path) -> None:
    meta = json.loads(meta_path.read_text())
    _write_cleanroom_prefix(meta, stage)

    os.environ["SE64_CLEAN_ROOM_DRIVER"] = "1"
    os.environ["SE64_FRESH_PREFIX"] = "1"
    os.environ["SE64_DISPATCH_DIET"] = "1"
    os.environ["SE64_QUIET_PRELUDE"] = "1"
    os.environ["SE64_DIRECT_CALLS"] = "1"

    sys.path.insert(0, str(HERE))
    sys.path.insert(0, str(HERE / "linux"))
    import audiotf_driver_patch64
    import coop_client_driver_patch64
    import ctdfixes_driver_patch64
    import d3dtf_driver_patch64
    import jobspin_driver_patch64
    import modload_driver_patch64
    import nt_driver_patch64
    import nt_import_fns64 as R
    import ntbridge_driver_patch64
    import prepare_pool_probe
    import ptrfast_driver_patch64
    import qolfix_driver_patch64
    import render_res_driver_patch64
    import skse_driver_patch64

    img = CleanRoomImage(meta)
    thunks = {int(t, 16): (d, n, int(i, 16)) for t, d, n, i in meta["imports"]}
    (stage / "thunks.txt").write_text(
        "".join(f"{t:x} {d} {n} {i:x}\n" for t, (d, n, i) in sorted(thunks.items()))
    )
    subprocess.run(
        [sys.executable, str(HERE / "ntdiag_names64.py"),
         "--thunks", str(stage / "thunks.txt"),
         "--out", str(stage / "nt_diag_names64.h")],
        check=True,
    )
    prepare_pool_probe.prepare(
        stage, img, [], main_continuation=True, parallel_all=True, parallel_hot=True
    )
    text = (stage / "child-locale-driver.c").read_text()
    text = nt_driver_patch64.patch(text)
    (stage / "in_nt.c").write_text(text)
    subprocess.run(
        [sys.executable, str(HERE / "nt_import_threads64.py"),
         "--driver", str(stage / "in_nt.c"), "--thunks", str(stage / "thunks.txt"),
         "--src", str(HERE), "--out", str(stage)],
        check=True,
    )
    subprocess.run(
        [sys.executable, str(HERE / "nt_import_classify64.py"),
         "--in-tsv", str(stage / "import_threads.tsv"),
         "--out-tsv", str(stage / "classes.tsv"),
         "--summary", str(stage / "classes.json")],
        check=True,
    )
    text, _ = R.build(text, thunks, R.read_classes(str(stage / "classes.tsv")), ntdiag_stamp=True)
    if not text.startswith('#include "region_gates64.h"'):
        text = '#include "region_gates64.h"\n' + text

    for mod in (
        d3dtf_driver_patch64,
        audiotf_driver_patch64,
        ntbridge_driver_patch64,
        ptrfast_driver_patch64,
        qolfix_driver_patch64,
        jobspin_driver_patch64,
        modload_driver_patch64,
        ctdfixes_driver_patch64,
        coop_client_driver_patch64,
        skse_driver_patch64,
    ):
        fn = getattr(mod, "patch", None) or getattr(mod, "patch_driver", None)
        if fn is None:
            raise RuntimeError(f"No patch/patch_driver entrypoint in {mod.__name__}")
        try:
            res = fn(text)
        except ValueError as err:
            if "already patched" in str(err).lower():
                print(f"DRIVER_PATCH_SKIP (already present): {mod.__name__}", flush=True)
                continue
            raise
        text = res[0] if isinstance(res, tuple) else res
        print(f"DRIVER_PATCH_OK: {mod.__name__}", flush=True)

    if render_res_driver_patch64.OLD_BLOCK in text:
        hdr = (HERE / "prefs_window_profile64.h").read_text()
        if not hdr.endswith("\n"):
            hdr += "\n"
        text = text.replace(render_res_driver_patch64.OLD_BLOCK, hdr, 1)

    (stage / "child-locale-driver.c").write_text(text)
    print(f"CLEANROOM_DRIVER_STAGE_OK: {stage / 'child-locale-driver.c'} ({len(text)} bytes)")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--meta", type=Path, default=HERE / "cleanroom_gog1179_meta.json")
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()
    build_cleanroom_stage(args.meta, args.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
