"""Compatibility entry point for the shared driver export ABI.

Use driver_exports64.py for new callers. The legacy command delegates to the
same generator so HOST, remote and Android exports cannot diverge.
"""
import argparse
from pathlib import Path
from driver_exports64 import host_recipe64

patch_host_fp_exports64 = host_recipe64

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('input', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    args.output.write_text(patch_host_fp_exports64(args.input.read_text()))
