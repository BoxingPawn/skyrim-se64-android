"""Opt-in, checked scalar-memory emission. Canonical lift hashes stay unchanged.

Only scalar helper calls in generated function text change. Memory lookup,
step/safepoint calls and instruction publication use the existing runtime.
"""
import re


def scalar_memory_body64(body):
    """Return emitted body and count of replaced load/store call sites."""
    return re.subn(r'\bse_(load|store)\(',
                   lambda m: 'se_scalar_' + m.group(1) + '64(', body)


def scalar_memory_module64(module):
    """Transform a generated module after its canonical body digest is saved."""
    updated, count = scalar_memory_body64(module)
    if count:
        marker = '#include "body_abi64.h"\n'
        if marker not in updated:
            raise ValueError('scalar memory module requires body_abi64.h include')
        updated = updated.replace(marker, marker + '#include "scalar_memory64.h"\n', 1)
    return updated, count
