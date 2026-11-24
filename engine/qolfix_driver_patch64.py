#!/usr/bin/env python3
"""R21 se64-opus-qolfix: fail-closed text patch for an existing derived driver
(e.g. driver-ptrfast.c):
  1. Replace the fatal _exit(11) main-continuation.json writer with the
     non-fatal se64_write_main_continuation_report64() helper (main_report64.h),
     which logs a stderr warning and lets normal game quit exit 0.
  2. Wire se64_tf_sleep64's limsleep gate to jobwake64.h's unified
     se64_limsleep_should_sleep64(c) (default ON, fail-closed byte-verified,
     honoring SE64_LIMSLEEP=0 from frame 0 and live se64.jobwake nolimsleep).

usage: qolfix_driver_patch64.py <in.c> <out.c>
"""
import sys

INC_ANCHOR = '#include "stack_profile64.h"\n'
REPORT_OLD = (
    '         FILE*report=fopen("main-continuation.json","w");\n'
    '         if(!report)_exit(11);\n'
    '         fprintf(report,"{\\"scope\\":\\"native diagnostic only; no original concurrent oracle\\",'
    '\\"start\\":\\"0x140d02bd7\\",\\"last_target\\":\\"0x%llx\\",\\"rip\\":\\"0x%llx\\",'
    '\\"status\\":%d,\\"completed_return_fragments\\":%u,\\"rcx\\":\\"0x%llx\\",'
    '\\"rdx\\":\\"0x%llx\\",\\"r8\\":\\"0x%llx\\",\\"r9\\":\\"0x%llx\\",\\"rsp\\":\\"0x%llx\\",'
    '\\"readiness_semaphore_count\\":%u}\\n",(unsigned long long)target,(unsigned long long)c.rip,'
    'status,fragments,(unsigned long long)c.r[1],(unsigned long long)c.r[2],'
    '(unsigned long long)c.r[8],(unsigned long long)c.r[9],(unsigned long long)c.r[4],(unsigned)state[18]);\n'
    '         if(fclose(report))_exit(11);'
)
REPORT_NEW = (
    '         (void)se64_write_main_continuation_report64("main-continuation.json",'
    'target,c.rip,status,fragments,c.r[1],c.r[2],c.r[8],c.r[9],c.r[4],(unsigned)state[18]);'
)

LIMSLEEP_OLD_COND = (
    'if(__atomic_load_n(&se64_jobwake_limsleep64,__ATOMIC_RELAXED)&&se64_limsleep_site64(c)){'
)
LIMSLEEP_NEW_COND = 'if(se64_limsleep_should_sleep64(c)){'

LIMSLEEP_OLD_DEF = (
    '/* root limsleep: true only for the Sleep(0) call of the ORIGINAL frame limiter (return address 0x140e46258,\n'
    ' * bytes 0x140e46250 = 33 c9 ff 15 e0 a2 90 00 = xor ecx,ecx; call [rip+0x90a2e0] (KERNEL32 Sleep));\n'
    ' * the byte check runs once and is cached (fail closed: any mismatch keeps the sched_yield path). */\n'
    '__attribute__((weak)) int se64_jobwake_limsleep64; /* defined/parsed in jobwake64.h (token limsleep) */\n'
    'static int se64_limsleep_site64(SeCpu*c){\n'
    ' static int verified; /* 0 unknown, 1 ok, -1 mismatch */\n'
    ' const uint64_t*sp=(const uint64_t*)se_ptr(c,c->r[4],8,0);\n'
    ' if(!sp||*sp!=UINT64_C(0x140e46258))return 0;\n'
    ' int v=__atomic_load_n(&verified,__ATOMIC_RELAXED);\n'
    ' if(!v){\n'
    '  static const unsigned char want[8]={0x33,0xc9,0xff,0x15,0xe0,0xa2,0x90,0x00};\n'
    '  const unsigned char*code=(const unsigned char*)se_ptr(c,UINT64_C(0x140e46250),8,0);\n'
    '  v=(code&&!memcmp(code,want,8))?1:-1;\n'
    '  __atomic_store_n(&verified,v,__ATOMIC_RELAXED);\n'
    '  fprintf(stderr,"nt64 limsleep site verified=%d\\n",v);\n'
    ' }\n'
    ' return v==1;\n'
    '}\n'
)


def once(text, old, new, label):
    n = text.count(old)
    if n != 1:
        raise ValueError(f'qolfix_driver_patch64: {label} anchor count {n} != 1')
    return text.replace(old, new, 1)


def patch(text):
    if '#include "main_report64.h"' in text:
        raise ValueError('qolfix_driver_patch64: already patched (main_report64.h present)')
    text = once(text, INC_ANCHOR, INC_ANCHOR + '#include "main_report64.h"\n', 'stack_profile64.h')
    text = once(text, REPORT_OLD, REPORT_NEW, 'main-continuation.json')
    if '_exit(11)' in text:
        raise ValueError('qolfix_driver_patch64: unexpected _exit(11) remaining')
    if LIMSLEEP_OLD_COND in text:
        text = once(text, LIMSLEEP_OLD_DEF, '', 'se64_limsleep_site64 def')
        text = once(text, LIMSLEEP_OLD_COND, LIMSLEEP_NEW_COND, 'limsleep cond')
    elif LIMSLEEP_NEW_COND not in text:
        raise ValueError('qolfix_driver_patch64: neither old nor new limsleep hook found')
    return text


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit('usage: qolfix_driver_patch64.py <in.c> <out.c>')
    src = open(sys.argv[1]).read()
    out = patch(src)
    open(sys.argv[2], 'w').write(out)
    print('qolfix_driver_patch64: OK')
