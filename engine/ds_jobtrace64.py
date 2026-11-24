"""Opt-in build transform: per-guest-thread import/wait accounting.

Applied by prepare_pool_probe.prepare() only when SE64_JOBTRACE_BUILD=1, so the
default driver stays byte-identical. It adds ds_jobtrace64.h and wraps the ONE
import-dispatch entry (`dispatch_impl`, called by the appended `dispatch`
wrapper and, after parallel_all64, by `dispatch_all_inner64`).

Semantics: nothing is read or written in guest state. The wrapper only reads
the calling CPU's step counter and the argument registers that the original
call already placed there, and times the host call. Guest registers, flags,
MXCSR, LastError, memory, instruction accounting and import results are
untouched; the profile is off unless SE64_JOBTRACE is set at run time.
"""
MARKER = '/* ds-jobtrace64: per-guest-thread import/wait accounting (opt-in) */'

INCLUDE = '#include "ds_jobtrace64.h"\n' + MARKER + '\n'

# The one import-dispatch call site of the assembled driver: the body of
# dispatch_all_inner64 (child_pool_probe.patch_driver appends the `dispatch`
# wrapper; parallel_all64 renames the original body). It is NOT the SEH tail
# trampoline in child_eh_dispatch_inner64, which also calls dispatch_impl.
ANCHOR = 'else{child_stop_before64(c,target,&stopcall);rc=dispatch_impl(c,target);}}'


# ms argument per timed target: Sleep(ms)=RCX, WaitForMultipleObjects(ms)=R8,
# WaitForSingleObject(Ex)(handle,ms,...)=RDX. Plain register reads only.
TIMED = r'''else{child_stop_before64(c,target,&stopcall);
  uint64_t ds_ms=target==UINT64_C(0x7001000880)?c->r[1]:(target==UINT64_C(0x7001000550)?c->r[8]:c->r[2]);
  uint64_t ds_t0=se_ds_jt_begin64(c->steps,target);
  rc=dispatch_impl(c,target);
  se_ds_jt_end64(target,rc?rc:(int)(uint32_t)c->r[0],ds_t0,ds_ms,c->steps);
  se_ds_jt_plain64(target);}}'''


def patch_jobtrace64(source):
    if MARKER in source:
        raise ValueError('ds-jobtrace64 already applied')
    if source.count(ANCHOR) != 1:
        raise ValueError('ds-jobtrace64 requires exactly one dispatch_impl call site, found %d'
                         % source.count(ANCHOR))
    source = INCLUDE + source
    source = source.replace(ANCHOR, TIMED, 1)
    return source
