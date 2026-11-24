"""Opt-in inline FP fast-path pass (--fp-inline). Pure textual, reversible.

Rewrites every `se_fp_scalar(c,SE_FP_<KIND>,` call whose kind is a literal enum
constant to `se_fpi(c,SE_FP_<KIND>,` and adds `#include "fp_inline64.h"` after
body_abi64.h. The canonical lifted text/digests are untouched (the pass runs after
hashing, like inline-ALU); `configure_fp_inline_module64(module, False)` restores the
canonical text exactly."""
import re

SITE = re.compile(r'\bse_fp_scalar\(c,(SE_FP_[A-Z0-9_]+),')
DERIVED = re.compile(r'\bse_fpi\(c,(SE_FP_[A-Z0-9_]+),')
INCLUDE = '#include "fp_inline64.h"\n'
MARKER = '#include "body_abi64.h"\n'
HEADERS = ('fp_inline64.h', 'fp_fast_core64.h')


def fp_inline_module64(module):
    updated, count = SITE.subn(lambda m: 'se_fpi(c,' + m.group(1) + ',', module)
    if count and INCLUDE not in updated:
        if MARKER not in updated:
            raise ValueError('fp-inline module requires body_abi64.h include')
        updated = updated.replace(MARKER, MARKER + INCLUDE, 1)
    return updated, count


def configure_fp_inline_module64(module, enabled):
    """Revert any derived FP-inline text, then apply it again if enabled."""
    canonical = DERIVED.sub(lambda m: 'se_fp_scalar(c,' + m.group(1) + ',', module)
    canonical = canonical.replace(INCLUDE, '')
    if not enabled:
        return canonical, 0
    return fp_inline_module64(canonical)
