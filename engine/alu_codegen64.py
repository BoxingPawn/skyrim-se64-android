"""Optional width/condition specialization after canonical lift hashing."""
import re


def inline_alu_module64(module):
    updated, count = re.subn(r'\bse_(add|sub|logic|incdec|cond|reg|put)\(',
                             lambda m: 'se_alu_' + m.group(1) + '64(', module)
    if count:
        marker = '#include "body_abi64.h"\n'
        if marker not in updated:
            raise ValueError('inline ALU module requires body_abi64.h include')
        updated = updated.replace(marker, marker + '#include "alu_inline64.h"\n', 1)
    return updated, count


def configure_perf_module64(module, scalar_memory=False, inline_alu=False):
    """Reconfigure a cached AOT module without relifting its canonical body.

    Only symbols/includes introduced by these two deterministic passes are
    reversed. This also makes disabling a previously enabled option effective.
    """
    from scalar_codegen64 import scalar_memory_module64
    canonical = re.sub(r'\bse_alu_(add|sub|logic|incdec|cond|reg|put)64\(',
                       lambda m: 'se_' + m.group(1) + '(', module)
    canonical = re.sub(r'\bse_scalar_(load|store)64\(',
                       lambda m: 'se_' + m.group(1) + '(', canonical)
    for header in ('alu_inline64.h', 'scalar_memory64.h'):
        canonical = canonical.replace('#include "' + header + '"\n', '')
    scalar_sites = alu_sites = 0
    if scalar_memory:
        canonical, scalar_sites = scalar_memory_module64(canonical)
    if inline_alu:
        canonical, alu_sites = inline_alu_module64(canonical)
    return canonical, scalar_sites, alu_sites
