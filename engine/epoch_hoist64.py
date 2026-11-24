"""Opt-in --epoch-hoist: one memory-map epoch value per fast block instead of one per access.

The shipped `--region-fast` profile compares every validated memory window against
the global memory-map epoch, reading it with an acquire load at *every* guest
memory access (`se_mem_epoch_load64()`), i.e. one LDAR per access on ARM64 - ~90 %
of the data-path ordered loads (docs/SE64-STACKPRIVATE.md section 6). A window
only has to be re-checked when the epoch can actually have changed, and that is
provable at run time:

  * turn/quiescence invariant: while a native thread holds the guest turn (serial
    profile) or its parallel epoch pin (`SeExecutionTurn.epoch_active`, parallel
    profile) no other thread executes guest code, and every
    `se_mem_epoch_bump64()` site is reached from guest code or a guest import;
  * `se_play_enter64()` returns 1 only when the scheduler provably cannot yield
    inside the block (identical predicate to `se_step_block_fast64`), so a fast
    block keeps the turn from its leader to its last instruction;
  * a native import dispatch - the only way a body can reach a bump of its own -
    is followed by an explicit ticket invalidation (this pass), and no other
    helper a generated body may call can bump or yield (checked against an
    explicit allow-list; an unknown callee makes the pass refuse the body).

So a block-play body keeps the epoch in a native local (`se_epoch_ticket_local64`,
register-resident - the fast front end takes it as a parameter, it is never
spilled to a TLS cell or a struct) that is refreshed at a fast block leader and
invalidated at every point where the invariant can break: a slow block
instruction boundary (`se_play_slow64` may yield) and every import dispatch.
The invalid ticket is `SE_EPOCH_TICKET_NONE64` (0x8000000000000000): windows are
only ever filled with a live epoch (>=1) or cleared to 0, so the sentinel can never
match one and an invalid ticket simply runs the unchanged exact path.

Bodies without the block-play profile keep the shipped per-access read (the pass
passes `se_mem_epoch_load64()` at their site calls), because a per-instruction
`se_step` boundary may yield between two accesses and would need one acquire load
per instruction - strictly worse than one per access.

Reversible derived-source pass over already generated bodies. It never touches
canonical instruction text, runtime.h, SeCpu or the body ABI. With the option off
the pass is not invoked and the output is byte-identical.
"""
import re

LOCAL = 'se_body_tls_local64'
TICKET = 'se_epoch_ticket_local64'
TICKET_DECL = 'uint64_t ' + TICKET + '=SE_EPOCH_TICKET_NONE64;'
# Bodies without region sites do not include region_site_access64.h (which owns the macro).
SENTINEL_DEFINE = '#define SE_EPOCH_TICKET_NONE64 UINT64_C(0x8000000000000000) /* epoch-hoist sentinel */'

# Block-leader guard, braced form (with the explicit rip store).
PLAY_GUARD = re.compile(r'^if\(__builtin_expect\(!se_pf64,0\)\)\{c->rip=UINT64_C\(0x[0-9a-f]+\);'
                        r'if\(se_play_slow64\(c,UINT64_C\(0x[0-9a-f]+\)\)\)return c->error;\}$')
# Block-leader guard, short-circuit form (rip stored on the previous line).
PLAY_GUARD_SC = re.compile(r'^if\(__builtin_expect\(!se_pf64,0\)&&(se_play_slow64\(c,UINT64_C\(0x[0-9a-f]+\)\))\)'
                           r'return c->error;$')
# CODEGEN13 --play-lean: the unproved arm is one call to the per-body legacy boundary.
# The ticket still has to die on that path (a slow boundary may have yielded), so the
# same rewrite applies, only around the folded call.
PLAY_GUARD_LEAN = re.compile(r'^if\(__builtin_expect\(!se_pf64,0\)\)if\((se_play_legacy64\(c,UINT64_C\(0x[0-9a-f]+\)\))\)'
                             r'return c->error;$')
LEADER = re.compile(r'^se_pf64=se_play_enter64\(c,[0-9]+,se_cached_tls_se_shadow_platform64\(&'
                    + LOCAL + r', c\)\);$')
CAPTURE = re.compile(r'^SeBodyTls64 ' + LOCAL + r' = se_body_tls_capture64\(\);$')
# The two inline fast front ends take the epoch value as their second argument.
SITE = re.compile(r'\b(se_region_site_se_(?:load|store|vload|vstore|atomic|atomic_delta32))\('
                  + re.escape('&' + LOCAL) + r',')
# Import dispatch statements (the ticket cannot survive them).
IMPORT = re.compile(r'\bse_cached_tls_se_(?:call|call_static)\(')

# Helpers a generated body may call. Every one of them is a pure register/flags/
# FP/observer/window helper: none can bump the memory-map epoch and none can yield
# the guest turn. A name outside this set and outside INVALIDATING makes the pass
# refuse the body instead of silently keeping a ticket across an unknown call.
ALLOWED = frozenset('''
se_add se_bsf se_bsr se_carry se_cmpps64 se_comiss se_cond se_div se_divss se_fence
se_fp_scalar se_fpi se_imul se_imul1 se_incdec se_lane se_logic se_minmaxps64 se_minmaxss
se_mul32 se_mul64 se_put se_rdtsc64 se_reg se_register_span_alu64 se_register_span_ready64
se_rotate se_setlane se_sext se_shift se_sub se_tail se_tail_static se_ucomiss se_win_slots64
se_zen4_rcp se_zen4_rsqrt se_body_tls_capture64 se_play_enter64 se_play_slow64 se_play_legacy64 se_step
se_cached_tls_se_instruction_observe64 se_cached_tls_se_shadow_platform64
se_cached_tls_se_ptr se_cached_tls_se_rep_stos32
se_region_site_se_load se_region_site_se_store se_region_site_se_vload se_region_site_se_vstore
se_region_site_se_atomic se_region_site_se_atomic_delta32
se_region_site_se_load_priv se_region_site_se_store_priv
se_region_site_se_vload_priv se_region_site_se_vstore_priv
se_loc_enter64 sl_add sl_carry sl_comisd sl_comiss sl_cond sl_imul sl_incdec
sl_logic sl_put sl_reg sl_rotate sl_shift sl_sub sl_ucomisd sl_ucomiss
se_idiv se_cmpsb64 se_scas64 se_stosb64 se_lodsb64 se_pause se_spinwait_pause64
se_rep_movs64 se_df64 se_fp_sqrt64 se_cvttpd2dq64 se_movmskpd64 se_minmaxsd64
se_comisd se_ucomisd se_x87_f2xm1 se_x87_farith se_mem_epoch_load64
se_cached_tls_se_load se_cached_tls_se_store se_cached_tls_se_vload se_cached_tls_se_vstore
se_cached_tls_se_atomic se_cached_tls_se_atomic_delta32
se_cached_tls_se_rep_stos16 se_cached_tls_se_rep_stos64
se_cached_tls_se_cpuid se_cached_tls_se_xgetbv
'''.split())
# Import dispatch: handled by this pass (explicit invalidation after the statement).
INVALIDATING = frozenset('se_cached_tls_se_call se_cached_tls_se_call_static se_cached_tls_se_ret'.split())
# Non-helper C constructs and the body's own symbols.
C_NAMES = frozenset('''for if while switch return sizeof memcpy memset UINT64_C UINT32_C
__builtin_expect __builtin_bswap32 __builtin_bswap64 __atomic_fetch_add __atomic_fetch_or
__atomic_fetch_sub __atomic_load_n
__atomic_store_n SE_BODY_ABI_INIT64'''.split())

CALL = re.compile(r'\b([A-Za-z_][A-Za-z0-9_]*)\s*\(')
ACCESS = re.compile(r'\bse_region_site_se_(?:load|store|vload|vstore|atomic|atomic_delta32)\b')


def header64(text, name='region_sites64.h'):
    """Derive region_sites64.h: the two window entry points take the caller's epoch value.

    `se_region_site_ptr64` / `se_region_site_ptr_miss64` are the only functions that read the
    global epoch for the window path; both get one extra `uint64_t se_epoch` argument and use
    it instead of the acquire load (so the fill stores the caller's validated epoch). The
    loop-hoisting arming path keeps its own read and cannot be combined with --epoch-hoist.
    """
    if name != 'region_sites64.h':
        raise ValueError('epoch hoist: unknown header %s' % name)
    if text.count('uint64_t e=se_mem_epoch_load64();') != 3:
        raise ValueError('epoch hoist: region_sites64.h epoch reads changed')
    for sig in ('SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t address,size_t n,int write){',
                'SeBodyTls64*t,size_t*site,SeCpu*c,uint64_t address,size_t n,int write){'):
        if text.count(sig) < 1:
            raise ValueError('epoch hoist: %s signature changed' % name)
        text = text.replace(sig, sig.replace('SeBodyTls64*t,', 'SeBodyTls64*t,uint64_t se_epoch,', 1))
    # Only the window TEST of se_region_site_ptr64 takes the caller's value. The fill path
    # (se_region_site_ptr_miss64) and the loop-hoist arming path keep their own live read, so
    # a window is always stored with a currently valid epoch - an invalid ticket can therefore
    # never be written into a window and can never match one.
    read = 'uint64_t e=se_mem_epoch_load64();'
    first = text.index(read)
    second = text.index(read, first + 1)
    text = text[:second] + 'uint64_t e=se_epoch;' + text[second + len(read):]
    old_call = 'return se_region_site_ptr_miss64(t,w,c,address,n,write);'
    if text.count(old_call) != 1:
        raise ValueError('epoch hoist: window miss call changed')
    text = text.replace(old_call, 'return se_region_site_ptr_miss64(t,se_epoch,w,c,address,n,write);')
    # The loop-hoist site fallback is compiled whenever the fast profile is on, so it must
    # keep a valid call: it reads the live epoch (that path is unreachable with --epoch-hoist,
    # which refuses --region-hoist).
    old_lh = 'return se_region_site_ptr64(t,w,c,address,n,write);'
    if text.count(old_lh) != 1:
        raise ValueError('epoch hoist: loop-hoist site fallback changed')
    text = text.replace(old_lh, 'return se_region_site_ptr64(t,se_mem_epoch_load64(),w,c,address,n,write);')
    guard = ('#if defined(SE64_REGION_HOIST64)\n'
             '#error "--region-hoist cannot be combined with --epoch-hoist: the hoist arming path owns its own epoch read"\n'
             '#endif\n')
    return guard + text


def called_names64(text):
    """Every identifier used as a call in the body text, minus the body's own names."""
    out = set()
    for m in CALL.finditer(text):
        name = m.group(1)
        if name in C_NAMES or name in ALLOWED or name in INVALIDATING:
            continue
        if name.startswith('se_f_') or name.startswith('se_body_abi_') or name.startswith('se_body_entry_'):
            continue
        out.add(name)
    return out


def applies64(text):
    """Only block-play bodies keep a ticket; the others get the shipped per-access read."""
    return 'se_play_enter64(' in text


def module64(text, strict=True):
    """Rewrite one generated body. Returns (text, counts). Raises on an unknown callee."""
    if TICKET in text:
        raise ValueError('epoch hoist already applied')
    unknown = called_names64(text)
    if unknown and strict:
        raise ValueError('epoch hoist: unknown callee(s) %s' % ','.join(sorted(unknown)))
    play = applies64(text)
    epoch_arg = TICKET if play else 'se_mem_epoch_load64()'
    lines = text.split('\n')
    out = []
    leaders = guards = imports = sites = 0
    for line in lines:
        if CAPTURE.match(line):
            out.append(line)
            if play:
                out.append(TICKET_DECL)
            continue
        if LEADER.match(line):
            out.append(line)
            # One acquire load per block; a slow block cannot keep a ticket.
            out.append('if(se_pf64){if(' + TICKET + '==SE_EPOCH_TICKET_NONE64)' + TICKET + '=se_mem_epoch_load64();}else ' + TICKET + '=SE_EPOCH_TICKET_NONE64;')
            leaders += 1
            continue
        if PLAY_GUARD.match(line):
            # Only the slow path may have yielded: drop the ticket there, keep it on a fast block.
            out.append(line[:-1] + TICKET + '=SE_EPOCH_TICKET_NONE64;}')
            guards += 1
            continue
        m = PLAY_GUARD_SC.match(line)
        if m:
            out.append('if(__builtin_expect(!se_pf64,0)){if(' + m.group(1) + ')return c->error;' + TICKET + '=SE_EPOCH_TICKET_NONE64;}')
            guards += 1
            continue
        m = PLAY_GUARD_LEAN.match(line)
        if m:
            out.append('if(__builtin_expect(!se_pf64,0)){if(' + m.group(1) + ')return c->error;' + TICKET + '=SE_EPOCH_TICKET_NONE64;}')
            guards += 1
            continue
        n = len(SITE.findall(line))
        if n:
            line = SITE.sub(lambda mm: mm.group(1) + '(&' + LOCAL + ',' + epoch_arg + ',', line)
            sites += n
        out.append(line)
        if play and IMPORT.search(line):
            # A native import may bump the map or yield the turn: the ticket dies here.
            out.append(TICKET + '=SE_EPOCH_TICKET_NONE64;')
            imports += 1
    if play and not leaders:
        raise ValueError('epoch hoist: block-play body without a block leader')
    text_out = '\n'.join(out)
    if play and 'region_site_access64.h' not in text_out:
        # The sentinel lives in region_site_access64.h, which a body without region sites
        # does not include. Define it locally instead of pulling in the whole site header.
        lines = text_out.split('\n')
        last = max((i for i, line in enumerate(lines) if line.startswith('#include')), default=-1)
        lines.insert(last + 1, SENTINEL_DEFINE)
        text_out = '\n'.join(lines)
    return text_out, {'applied': 1 if play else 0, 'leaders': leaders, 'guards': guards,
                            'imports': imports, 'sites': sites,
                            'accesses': len(ACCESS.findall(text))}


def apply64(text):
    """Idempotent builder entry: a body that already carries a ticket is returned unchanged.

    The pass is deterministic, so a re-run cannot improve it; this keeps a parallel or
    restarted generation from failing on bodies it already transformed."""
    if TICKET in text:
        return text, {'applied': 0, 'leaders': 0, 'guards': 0, 'imports': 0, 'sites': 0, 'accesses': 0}
    return module64(text)


def reverse64(text):
    """Exact inverse of module64 (used by the reversibility contract)."""
    text = re.sub(r'^' + re.escape(TICKET_DECL) + r'\n', '', text, flags=re.M)
    text = re.sub(r'^if\(se_pf64\)\{if\(' + re.escape(TICKET) + r'==SE_EPOCH_TICKET_NONE64\)'
                  + re.escape(TICKET) + r'=se_mem_epoch_load64\(\);\}else '
                  + re.escape(TICKET) + r'=SE_EPOCH_TICKET_NONE64;\n', '', text, flags=re.M)
    text = re.sub(r'^' + re.escape(TICKET) + r'=SE_EPOCH_TICKET_NONE64;\n', '', text, flags=re.M)
    text = re.sub(r'^if\(__builtin_expect\(!se_pf64,0\)\)\{if\((se_play_slow64\(c,UINT64_C\(0x[0-9a-f]+\)\))\)'
                  r'return c->error;' + re.escape(TICKET) + r'=SE_EPOCH_TICKET_NONE64;\}$',
                  r'if(__builtin_expect(!se_pf64,0)&&\1)return c->error;', text, flags=re.M)
    text = re.sub(r'^if\(__builtin_expect\(!se_pf64,0\)\)\{if\((se_play_legacy64\(c,UINT64_C\(0x[0-9a-f]+\)\))\)'
                  r'return c->error;' + re.escape(TICKET) + r'=SE_EPOCH_TICKET_NONE64;\}$',
                  r'if(__builtin_expect(!se_pf64,0))if(\1)return c->error;', text, flags=re.M)
    text = text.replace(';' + TICKET + '=SE_EPOCH_TICKET_NONE64;}', ';}')
    text = text.replace('(&' + LOCAL + ',' + TICKET + ',', '(&' + LOCAL + ',')
    text = text.replace('(&' + LOCAL + ',se_mem_epoch_load64(),', '(&' + LOCAL + ',')
    return text


def census64(paths):
    """Static census over generated bodies: accesses vs emitted epoch loads."""
    import glob
    if isinstance(paths, str):
        paths = sorted(glob.glob(paths))
    total = {'bodies': 0, 'in_profile': 0, 'leaders': 0, 'guards': 0, 'imports': 0, 'sites': 0,
             'accesses': 0, 'epoch_loads_baseline': 0, 'epoch_loads_hoisted': 0, 'unknown': set()}
    for path in paths:
        text = open(path).read()
        total['bodies'] += 1
        total['unknown'] |= called_names64(text)
        total['accesses'] += len(ACCESS.findall(text))
        total['epoch_loads_baseline'] += len(ACCESS.findall(text))
        try:
            derived, counts = module64(text)
        except ValueError:
            continue
        total['in_profile'] += counts['applied']
        for key in ('leaders', 'guards', 'imports', 'sites'):
            total[key] += counts[key]
        total['epoch_loads_hoisted'] += len(re.findall(r'\bse_mem_epoch_load64\b', derived))
    total['unknown'] = sorted(total['unknown'])
    return total


if __name__ == '__main__':
    import json
    import sys
    print(json.dumps(census64(sys.argv[1]), indent=1))
