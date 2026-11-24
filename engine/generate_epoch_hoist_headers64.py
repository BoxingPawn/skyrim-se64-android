#!/usr/bin/env python3
"""Generate only public runtime-derived headers for the --epoch-hoist contract.

Mirrors check_epoch_hoist64.py build_dir(): the epoch-ticket site header plus the
epoch-hoist-derived region_sites64.h the ticket front end compiles against
(quoted includes from the same directory win over the repo copies).
"""
from pathlib import Path
import sys
from cached_tls64 import cached_tls_header64
from region_sites64 import header64 as site_header64

def generate(out):
    root = Path(__file__).resolve().parent
    out = Path(out); out.mkdir(parents=True, exist_ok=True)
    runtime = (root / 'runtime.h').read_text()
    (out / 'cached_tls_helpers64.h').write_text(
        cached_tls_header64(runtime, (root / 'scalar_memory64.h').read_text())[0])
    (out / 'region_site_access64.h').write_text(
        site_header64(runtime, epoch=True, fast=True, vector_wide=False, epoch_ticket=True))
    import epoch_hoist64
    (out / 'region_sites64.h').write_text(
        epoch_hoist64.header64((root / 'region_sites64.h').read_text()))
    print('EPOCH_HOIST_HEADERS_GENERATED')

if __name__ == '__main__':
    generate(sys.argv[1])
