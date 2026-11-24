#!/usr/bin/env python3
"""Generate only public runtime-derived headers for the --stack-private contract.

Mirrors check_stack_private64.py derive(): the wide cached-TLS helpers, the
epoch+fast wide site header and the thread-private stack front end the
differential contract compiles against.
"""
from pathlib import Path
import sys
from cached_tls64 import cached_tls_header64
from region_sites64 import header64
import stack_private64

def generate(out):
    root = Path(__file__).resolve().parent
    out = Path(out); out.mkdir(parents=True, exist_ok=True)
    runtime = (root / 'runtime.h').read_text()
    scalar = (root / 'scalar_memory64.h').read_text()
    (out / 'cached_tls_helpers64.h').write_text(
        cached_tls_header64(runtime, scalar, vector_wide=True)[0])
    (out / 'region_site_access64.h').write_text(
        header64(runtime, epoch=True, fast=True, vector_wide=True))
    (out / 'stack_private64.h').write_text(stack_private64.header64())
    print('STACK_PRIVATE_HEADERS_GENERATED')

if __name__ == '__main__':
    generate(sys.argv[1])
