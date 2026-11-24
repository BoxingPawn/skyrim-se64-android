#!/usr/bin/env python3
"""Emit synthetic MUL64 contracts; no original PE, data or generated game body.

Run with Capstone installed:
  python tools/se64/generate_mul64_check.py /owned/synthetic.c
Then compile that output + check_mul64.c with -Itools/se64.
HOST: ./check write /owned/native-cases.bin; ARM: ./check read same-file.
"""
from pathlib import Path
import argparse
import importlib.util
from capstone import Cs, CS_ARCH_X86, CS_MODE_64


def load_function(path):
    spec = importlib.util.spec_from_file_location("mul64_test_lifter", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.Function


class SyntheticImage:
    def __init__(self, code):
        self.code = code
        self.decoder = Cs(CS_ARCH_X86, CS_MODE_64)
        self.decoder.detail = True

    def decode(self, pc):
        offset = pc - 0x1000
        if offset < 0 or offset >= len(self.code):
            raise ValueError("synthetic code bound")
        instruction = next(self.decoder.disasm(self.code[offset:], pc, count=1), None)
        if instruction is None:
            raise ValueError("invalid synthetic instruction")
        return instruction


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--lifter", type=Path, default=Path(__file__).with_name("lift.py"))
    args = parser.parse_args()
    Function = load_function(args.lifter)
    # Architectural test instructions, not copied game bytes or an image slice.
    forms = {
        "rsi": "48f7e6c3",       # MUL RSI; RET
        "rax": "48f7e0c3",       # MUL RAX; RET
        "rdx": "48f7e2c3",       # MUL RDX; RET
        "r9": "49f7e1c3",        # MUL R9; RET
        # MOV EAX,8; MUL RSI; MOV RDI,RAX; CMOVO RDI,R12; RET
        "sequence": "b80800000048f7e6488bf8490f40fcc3",
    }
    emitted = ['#include "runtime.h"']
    for name, code in forms.items():
        function = Function(SyntheticImage(bytes.fromhex(code)), 0x1000, max_span=64)
        assert not function.untranslated
        emitted.append(function.emit().replace(function.name, "mul_" + name))
    # Deliberately unsupported profiles retain explicit stops.
    for code in ("66f7e6c3", "f6e6c3", ):
        function = Function(SyntheticImage(bytes.fromhex(code)), 0x1000,
                            max_span=64, allow_untranslated=True)
        assert function.untranslated.get(0x1000) == "mul"
    args.output.write_text("\n\n".join(emitted) + "\n")


if __name__ == "__main__":
    main()
