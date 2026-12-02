#!/usr/bin/env python3
"""Clean-room build-time generator for libse64jit.so Clang -O2 hot kernels.

Reads the SHA-256-pinned full-function kernel specs from ../native_tier64.py
(ENGFIXES_SPECS, LZ4ZLIB_SPECS, MNFIX_REDIST_SPECS, MNFIX_MAIN_SPECS) and emits:
  - <out>/hot_kernels_glue.c   (C wrappers calling nt_mnfix64.h / nt_engfixes64.h / nt_lz4zlib64.h)
  - <out>/hot_kernels_table.rs (Rust metadata table with SHA-256 pins verified at runtime)

Zero copyrighted game bytes are read or emitted; every kernel activates at runtime
ONLY if the user's loaded PE bytes match every SHA-256 pin byte-for-byte.
"""
from __future__ import annotations

import ast
import sys
from pathlib import Path


def parse_specs(nt_py: Path):
    tree = ast.parse(nt_py.read_text())
    tables = {}
    for node in tree.body:
        if (
            isinstance(node, ast.Assign)
            and len(node.targets) == 1
            and isinstance(node.targets[0], ast.Name)
            and node.targets[0].id
            in ("ENGFIXES_SPECS", "LZ4ZLIB_SPECS", "MNFIX_REDIST_SPECS", "MNFIX_MAIN_SPECS")
        ):
            tables[node.targets[0].id] = ast.literal_eval(node.value)

    # Deduplicate by target VA: MNFIX takes priority over ENGFIXES on overlapping VAs.
    # Skip 0x140d41930 (se64_ef_cull_process64 requires NT-unit-internal se64_ef_nt_icall64).
    SKIP_VAS = {0x140d41930}
    merged = {}
    for name in ("ENGFIXES_SPECS", "LZ4ZLIB_SPECS"):
        for va, (fn, pins) in tables.get(name, {}).items():
            if isinstance(fn, str) and int(va) not in SKIP_VAS:
                merged[int(va)] = ("engfix", fn, pins)
    for img_specs in tables.get("MNFIX_REDIST_SPECS", {}).values():
        for va, (fn, pins) in img_specs.items():
            if isinstance(fn, str) and int(va) not in SKIP_VAS:
                merged[int(va)] = ("mnfix", fn, pins)
    for va, (fn, pins) in tables.get("MNFIX_MAIN_SPECS", {}).items():
        if isinstance(fn, str) and int(va) not in SKIP_VAS:
            merged[int(va)] = ("mnfix", fn, pins)
    return sorted(merged.items())


def main() -> None:
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} <native_tier64.py> <out_dir>")
    nt_py = Path(sys.argv[1])
    out_dir = Path(sys.argv[2])
    out_dir.mkdir(parents=True, exist_ok=True)

    entries = parse_specs(nt_py)

    c_lines = [
        "/* Auto-generated clean-room Clang -O2 hot-kernel bridge for libse64jit.so. */",
        "#include <stdio.h>",
        "#include \"nt_engfixes64.h\"",
        "#include \"nt_lz4zlib64.h\"",
        "#include \"nt_mnfix64.h\"",
        "",
        "extern int se64_jit_call_orig64(SeCpu *C, uint64_t va);",
        "",
    ]

    rs_lines = [
        "// Auto-generated clean-room hot-kernel SHA-256 pin table.",
        "extern \"C\" {",
    ]

    for va, (kind, fn, _pins) in entries:
        sym = f"se64_jit_hk_{va:016x}"
        rs_lines.append(f"    fn {sym}(c: *mut SeCpu) -> i32;")
        if kind == "mnfix":
            c_lines.append(
                f"int {sym}(SeCpu *C) {{\n"
                f"    int _mf = se64_mnfix_mode_c64(C);\n"
                f"    if (__builtin_expect(_mf != 0, 1)) {{\n"
                f"        int _r = {fn}(C, _mf);\n"
                f"        if (__builtin_expect(_r >= 0, 1)) return _r;\n"
                f"    }}\n"
                f"    return se64_jit_call_orig64(C, UINT64_C(0x{va:x}));\n"
                f"}}"
            )
        else:
            c_lines.append(
                f"int {sym}(SeCpu *C) {{\n"
                f"    if (__builtin_expect(se64_engfixes_on64(), 1)) {{\n"
                f"        int _r = {fn}(C);\n"
                f"        if (__builtin_expect(_r >= 0, 1)) return _r;\n"
                f"    }}\n"
                f"    return se64_jit_call_orig64(C, UINT64_C(0x{va:x}));\n"
                f"}}"
            )

    rs_lines.append("}")
    rs_lines.append("")
    rs_lines.append("pub const HOT_KERNELS: &[HotKernelSpec] = &[")
    for va, (_kind, fn, pins) in entries:
        sym = f"se64_jit_hk_{va:016x}"
        pin_strs = []
        for p_va, p_len, p_hex in pins:
            raw = bytes.fromhex(p_hex)
            if len(raw) != 32:
                raise ValueError(f"bad sha256 len for 0x{p_va:x}")
            arr = ", ".join(f"0x{b:02x}" for b in raw)
            pin_strs.append(f"PinSpan {{ va: 0x{int(p_va):x}, len: {int(p_len)}, sha256: [{arr}] }}")
        pins_joined = ", ".join(pin_strs)
        rs_lines.append(
            f"    HotKernelSpec {{ va: 0x{va:x}, name: \"{fn}\", func: {sym}, pins: &[{pins_joined}] }},"
        )
    rs_lines.append("];")

    (out_dir / "hot_kernels_glue.c").write_text("\n".join(c_lines) + "\n")
    (out_dir / "hot_kernels_table.rs").write_text("\n".join(rs_lines) + "\n")


if __name__ == "__main__":
    main()
