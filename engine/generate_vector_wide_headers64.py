#!/usr/bin/env python3
"""Generate only public runtime-derived headers for the --vector-wide contract.

Mirrors check_vector_wide64.py build_dir(...) with wide=True: the opaque-address
memoized wide cached-TLS helpers plus the epoch+fast wide site header
(the REGION_SITE half of the same contract).
"""
from pathlib import Path
import sys
from cached_tls64 import cached_tls_header64
from region_sites64 import header64

def generate(out):
    root = Path(__file__).resolve().parent
    out = Path(out); out.mkdir(parents=True, exist_ok=True)
    runtime = (root / 'runtime.h').read_text()
    scalar = (root / 'scalar_memory64.h').read_text()
    (out / 'cached_tls_helpers64.h').write_text(
        cached_tls_header64(runtime, scalar, opaque_addresses=True,
                            memoize_addresses=True, vector_wide=True)[0])
    (out / 'region_site_access64.h').write_text(
        header64(runtime, epoch=True, fast=True, vector_wide=True))
    print('VECTOR_WIDE_HEADERS_GENERATED')

if __name__ == '__main__':
    generate(sys.argv[1])
