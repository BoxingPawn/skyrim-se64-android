"""Opt-in codegen step for the direct bundle transfer (C7).

`aot_bundle64.py --direct-calls` runs this over every generated body source after
`bind_direct_calls` (which already binds *static* edges of the same bundle to
`se_call_entry`/`se_tail_entry`) and turns the *indirect* transfer sites into
site-cached forms:

    a=se_call(c,t,UINT64_C(0x...));            -> a=se_call_site(c,t,UINT64_C(0x...),&se64_direct_site_0);
    ...return se_tail(c,t);                    -> ...return se_tail_site(c,t,&se64_direct_site_3);

with one `static SeDirectSite64 se64_direct_site_N;` per rewritten site declared at the
top of the body translation unit. The site index is the deterministic occurrence order
inside that one body, so the output is reproducible for a given body source.

Nothing else changes: the guest return address, the return prediction, `call_depth`, the
TAIL_PENDING protocol and every in-body instruction boundary stay in the unchanged
`se_call`/`se_call_entry`/`se_tail`/`se_tail_entry` implementations. With the switch off
the emitted text is byte-identical (this module is a pure text transform that is never
called).
"""
import re

CALL_RE = re.compile(r'se_call\(c,t,(UINT64_C\(0x[0-9a-fA-F]+\))\)')
TAIL_RE = re.compile(r'se_tail\(c,t\)')
MARKER = '#include "body_abi64.h"\n'
INCLUDE = '#include "direct_calls64.h"\n'


def configure_direct_calls_module64(module):
    """Rewrite one body source. Returns (text, number of rewritten sites)."""
    sites = []

    def call(match):
        index = len(sites)
        sites.append(index)
        return 'se_call_site(c,t,%s,&se64_direct_site_%d)' % (match.group(1), index)

    updated = CALL_RE.sub(call, module)

    def tail(match):
        index = len(sites)
        sites.append(index)
        return 'se_tail_site(c,t,&se64_direct_site_%d)' % index

    updated = TAIL_RE.sub(tail, updated)
    if not sites:
        return module, 0
    if MARKER not in updated:
        raise ValueError('body module has no expected ABI include')
    # The site helpers must be visible to the body TU, but runtime.h is the
    # immutable AOT runtime identity (sha256(runtime.h) is the bundle/driver
    # runtime pin and every pinned capture's ABI tag), so the include goes into
    # the rewritten body text, after the ABI runtime.h include is complete.
    declarations = INCLUDE + 'static SeDirectSite64 ' + ','.join(
        'se64_direct_site_%d' % i for i in sites) + ';\n'
    updated = updated.replace(MARKER, MARKER + declarations, 1)
    return updated, len(sites)
