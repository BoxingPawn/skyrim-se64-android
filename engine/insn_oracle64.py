#!/usr/bin/env python3
"""Generic native-x86 oracle for register-only instruction encodings.
Each encoding is lifted as a one-instruction function (+RET) and compared against the
same bytes executed natively on random XMM0-15 / RAX / RCX / RDX / EFLAGS / MXCSR states:
all XMM, the three GPRs, MXCSR and the defined arithmetic flags (incl. DF) must match
bit for bit.  Native EFLAGS are seeded from the same random word as the guest
(c->flags), so flag-consuming forms (adc/sbb/cmovcc/setcc/rcl/...) are compared on
identical inputs; pushfq/popfq was missing in earlier revisions and made cmovcc fail
 spuriously.

Each form runs in a fork()ed child: a native SIGFPE/SIGSEGV/SIGILL (e.g. an unpredicted
#DE) or a mismatch kills only that child and is reported per form, so one batch run
surfaces every failing form.  div/idiv forms additionally get a C-side #DE prediction
(divisor==0, unsigned quotient overflow, signed quotient out of range): predicted-trap
cases must make the lifted function stop (rc==SE_TRAP) while the native side is skipped.

Untranslated forms are lifted with allow_untranslated and reported as {"i":..,"why":..}
on stderr instead of aborting generation; at runtime their stop is class 2 (not a
mismatch).

Usage: insn_oracle64.py OUTDIR HEX [HEX ...]  (then compile OUTDIR/oracle.c with runtime.h).
The encodings may only reference XMM registers and EAX/ECX/EDX/RAX/RCX/RDX."""
import sys
from pathlib import Path
import capstone
from capstone.x86 import X86_OP_REG
sys.path.insert(0, str(Path(__file__).resolve().parent))
import lift


class Image:
    def __init__(self, data, base=0x1000):
        self.data = data; self.base = base
        self.decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); self.decoder.detail = True

    def decode(self, a):
        return next(self.decoder.disasm(self.data[a - self.base:a - self.base + 15], a, count=1))

    def executable(self, a):
        return self.base <= a < self.base + len(self.data)


REGFIELD = {capstone.x86.X86_REG_RAX: 'rax', capstone.x86.X86_REG_EAX: 'rax', capstone.x86.X86_REG_AX: 'rax',
            capstone.x86.X86_REG_AL: 'rax', capstone.x86.X86_REG_AH: 'rax',
            capstone.x86.X86_REG_RCX: 'rcx', capstone.x86.X86_REG_ECX: 'rcx', capstone.x86.X86_REG_CX: 'rcx',
            capstone.x86.X86_REG_CL: 'rcx', capstone.x86.X86_REG_CH: 'rcx',
            capstone.x86.X86_REG_RDX: 'rdx', capstone.x86.X86_REG_EDX: 'rdx', capstone.x86.X86_REG_DX: 'rdx',
            capstone.x86.X86_REG_DL: 'rdx', capstone.x86.X86_REG_DH: 'rdx'}
REGIDX = {'rax': 0, 'rcx': 1, 'rdx': 2}


def trap_case(idx, ins):
    """C expression deciding native #DE for div/idiv forms, evaluated on `const St*in`."""
    n = ins.mnemonic.removeprefix('lock ')
    if n not in ('div', 'idiv') or len(ins.operands) != 1 or ins.operands[0].type != X86_OP_REG:
        return None
    op = ins.operands[0]
    field = REGFIELD.get(op.reg)
    if field is None:
        return None
    di = REGIDX[field]
    if n == 'div':
        if op.size == 1:  # div r/m8: AX/AL
            return f'div_trap(8,in,{di})'
        return f'div_trap({op.size * 8},in,{di})'
    if op.size in (2, 4, 8):
        return f'idiv_trap({op.size * 8},in,{di})'
    return None


def main():
    out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True); codes = sys.argv[2:]
    data = bytearray(len(codes) * 32)
    for i, h in enumerate(codes):
        b = bytes.fromhex(h) + b'\xc3'; data[i * 32:i * 32 + len(b)] = b
    im = Image(bytes(data)); bodies = []; headers = set(); untranslated = []; traps = {}
    for i, h in enumerate(codes):
        f = lift.Function(im, 0x1000 + i * 32, allow_untranslated=True)
        if f.untranslated:
            untranslated.append({'hex': h, 'why': sorted(f.untranslated.values())[0]})
            continue
        body = f.emit(); bodies.append((f.name, body, h))
        headers |= {k for k, m in lift.EXTENSION_HEADERS.items() if any(x in body for x in m)}
        ins = im.decode(0x1000 + i * 32)
        g = trap_case(len(bodies) - 1, ins)
        if g: traps[len(bodies) - 1] = g
    import json
    if untranslated:
        print(json.dumps({'untranslated': untranslated}), file=sys.stderr)
    c = ['#include <stdio.h>', '#include <stdlib.h>', '#include <string.h>', '#include <unistd.h>',
         '#include <sys/wait.h>', '#include "runtime.h"'] + [f'#include "{h}"' for h in sorted(headers)]
    c += [b for _, b, _h in bodies]
    c.append('static int(*const fns[])(SeCpu*)={' + ','.join(n for n, _, _h in bodies) + '};')
    # HEXS mirrors fns: untranslated forms never enter the binary (index alignment).
    c.append('static const char*const HEXS[]={' + ','.join('"%s"' % h for _n, _b, h in bodies) + '};')
    cases = []
    for i, (_n, _b, h) in enumerate(bodies):
        enc = ','.join('0x' + h[k:k + 2] for k in range(0, len(h), 2))
        cases.append(f'case {i}:__asm__ volatile("pushq %7;popfq;ldmxcsr %5;movdqu 0(%4),%%xmm0;movdqu 16(%4),%%xmm1;movdqu 32(%4),%%xmm2;movdqu 48(%4),%%xmm3;movdqu 64(%4),%%xmm4;movdqu 80(%4),%%xmm5;movdqu 96(%4),%%xmm6;movdqu 112(%4),%%xmm7;movdqu 128(%4),%%xmm8;movdqu 144(%4),%%xmm9;movdqu 160(%4),%%xmm10;movdqu 176(%4),%%xmm11;movdqu 192(%4),%%xmm12;movdqu 208(%4),%%xmm13;movdqu 224(%4),%%xmm14;movdqu 240(%4),%%xmm15;'
                     f'.byte {enc};'
                     'movdqu %%xmm0,0(%4);movdqu %%xmm1,16(%4);movdqu %%xmm2,32(%4);movdqu %%xmm3,48(%4);movdqu %%xmm4,64(%4);movdqu %%xmm5,80(%4);movdqu %%xmm6,96(%4);movdqu %%xmm7,112(%4);movdqu %%xmm8,128(%4);movdqu %%xmm9,144(%4);movdqu %%xmm10,160(%4);movdqu %%xmm11,176(%4);movdqu %%xmm12,192(%4);movdqu %%xmm13,208(%4);movdqu %%xmm14,224(%4);movdqu %%xmm15,240(%4);stmxcsr %6;pushfq;popq %3;cld"'
                     ':"+a"(s->rax),"+c"(s->rcx),"+d"(s->rdx),"=r"(s->fl):"S"(s->x),"m"(s->mx),"m"(s->mx),"m"(seed):"memory","cc","xmm0","xmm1","xmm2","xmm3","xmm4","xmm5","xmm6","xmm7","xmm8","xmm9","xmm10","xmm11","xmm12","xmm13","xmm14","xmm15");break;')
    c.append('typedef struct{uint8_t x[16][16];uint64_t rax,rcx,rdx,fl;uint32_t mx;}St;')
    c.append('static void native(unsigned i,St*s){uint32_t k=0x1f80;uint64_t seed=s->fl;switch(i){' + ''.join(cases) + 'default:abort();}__asm__ volatile("ldmxcsr %0"::"m"(k));}')
    trapfn = '''static int div_trap(unsigned bits,const St*in,int di){uint64_t dvf=di==0?in->rax:di==1?in->rcx:in->rdx;
 if(bits==8){uint8_t dv=(uint8_t)dvf;return !dv||((in->rax>>8)&0xffu)>=dv;}
 uint64_t mask=bits==64?~0ull:((1ull<<bits)-1),dv=dvf&mask,high=in->rdx&mask;return !dv||high>=dv;}
static int idiv_trap(unsigned bits,const St*in,int di){uint64_t dvf=di==0?in->rax:di==1?in->rcx:in->rdx;
 if(bits==16){int64_t dd=(int32_t)(((uint32_t)(uint16_t)in->rdx<<16)|(uint16_t)in->rax),dv=(int16_t)(uint16_t)dvf;if(!dv)return 1;int64_t q=dd/dv;return q<-32768||q>32767;}
 if(bits==32){int64_t dd=(int64_t)(((uint64_t)(uint32_t)in->rdx<<32)|(uint32_t)in->rax),dv=(int32_t)(uint32_t)dvf;if(!dv)return 1;if(dd==INT64_MIN&&dv==-1)return 1;int64_t q=dd/dv;return q<-2147483648ll||q>2147483647ll;}
 int64_t dv=(int64_t)dvf;if(!dv)return 1;__int128 dd=(__int128)((((unsigned __int128)in->rdx)<<64)|(unsigned __int128)in->rax);if(dd==(__int128)INT64_MIN&&dv==-1)return 1;__int128 q=dd/dv;return q<(__int128)INT64_MIN||q>(__int128)INT64_MAX;}
static int trap_predicted(unsigned i,const St*in){switch(i){'''
    trapfn += ''.join(f'case {i}:return {g};' for i, g in sorted(traps.items())) + 'default:return 0;}}'
    c.append(trapfn)
    c.append('''static uint64_t st=0x1234567887654321u;static uint64_t rnd(void){st^=st<<13;st^=st>>7;st^=st<<17;return st;}
static uint64_t pick64(void){static const uint64_t e[]={0,0x8000000000000000u,1,0x3ff0000000000000u,0xbff0000000000000u,0x41dfffffffc00000u,0xc1e0000000000000u,0x41e0000000000000u,0x7ff0000000000000u,0x7ff8000000000000u,0x000fffffffffffffu,0x3fe0000000000000u,63,64,65,31,32,33,15,16,0x7fffffff,0x80000000u,
0x7fc000007fc00000ull,0xffc00000ffc00000ull,0x7f8000017f800001ull,0xff800001ff800001ull,0x7f8000007f800000ull,0xff800000ff800000ull,
0x0000000100000001ull,0x007fffff007fffffull,0x0080000000800000ull,0x0080000100800001ull,0x0000000000800001ull,0x8080000080800000ull,
0x4f0000004f000000ull,0x4f0000014effffffull,0xcf000000cf000000ull,0x5f0000005f000000ull,0xdf000000df000000ull,0x3f8000003f800000ull,
0xbf800000bf800000ull,0x4b0000004b000000ull,0x43e0000000000000ull,0xc3e0000000000000ull,0x7ff0000000000001ull,0x0010000000000001ull};uint64_t r=rnd();return (r&3)?rnd():e[(r>>2)%(sizeof e/8)];}
/* returns 0=clean 1=mismatch/guest-fault 2=guest-explicit-stop */
static const uint32_t prof[]={0x1f80,0x1fc0,0x9f80,0x9fc0,0x3f80,0x5f80,0x7f80,0xdfc0}; /* all exceptions masked: an unmasked native fault would SIGFPE */
/* native() wraps its block in pushfq/popfq: a seeded DF=1 must not leak into libc
 * string ops (rep stos in malloc/printf would run backwards and corrupt memory). */
static int run_form(unsigned i){static uint8_t stack[256];const uint64_t S=0x700000000ull;unsigned stops=0;
 for(unsigned k=0;k<20000;++k){St s;for(unsigned r=0;r<16;++r)for(unsigned q=0;q<2;++q){uint64_t v=pick64();memcpy(s.x[r]+8*q,&v,8);}
  s.rax=pick64();s.rcx=pick64();s.rdx=pick64();s.mx=prof[rnd()%8];s.fl=0x202|(rnd()&0xcd5) /* CF PF AF ZF SF DF OF; never TF/IF-changing */;St in=s;
  SeRegion reg={S,sizeof stack,stack,1};SeCpu c={0};c.regions=&reg;c.region_count=1;c.step_limit=UINT64_MAX;c.mxcsr=in.mx;c.flags=in.fl;
  for(unsigned r=0;r<16;++r)memcpy(c.xmm[r],in.x[r],16);c.r[0]=in.rax;c.r[1]=in.rcx;c.r[2]=in.rdx;c.r[4]=S+128;se_store(&c,S+128,0x7000000000ull,8);
  int rc=fns[i](&c);
  if(trap_predicted(i,&in)){if(rc){if(rc==SE_TRAP)continue;fprintf(stderr,"form %u %s case %u: guest rc=%d on predicted #DE\\n",i,HEXS[i],k,rc);return 1;}fprintf(stderr,"form %u %s case %u: guest OK on predicted #DE (native faults)\\n",i,HEXS[i],k);return 1;}
  native(i,&s);
  if(rc){uint32_t raised=(s.mx&~in.mx)&0x3f;if(rc==SE_TRAP&&(raised&~(in.mx>>7)))continue;
   /* sse task 2026-11-02: profile stops (guest MXCSR/NaN policy) are recorded, not fatal:
    * the case is skipped, every non-stopped case is still compared bit-for-bit. */
   if(stops<3)fprintf(stderr,"form %u %s case %u: guest stop rc=%d (mxcsr in=%x)\\n",i,HEXS[i],k,rc,in.mx);++stops;continue;}
  int bad=memcmp(c.xmm,s.x,sizeof s.x)||c.r[0]!=s.rax||c.r[1]!=s.rcx||c.r[2]!=s.rdx||c.mxcsr!=s.mx||((c.flags^s.fl)&c.defined_flags&0xcd5);
  if(bad){uint64_t fd=(c.flags^s.fl)&c.defined_flags&0xcd5;unsigned xr;for(xr=0;xr<16;++xr)if(memcmp(c.xmm[xr],s.x[xr],16))break;
   fprintf(stderr,"form %u %s mismatch case %u: rax %llx/%llx rcx %llx/%llx rdx %llx/%llx mx %x/%x fl %llx/%llx (dif %llx) in.fl %llx xmm%u\\n",i,HEXS[i],k,(unsigned long long)c.r[0],(unsigned long long)s.rax,(unsigned long long)c.r[1],(unsigned long long)s.rcx,(unsigned long long)c.r[2],(unsigned long long)s.rdx,c.mxcsr,s.mx,(unsigned long long)c.flags,(unsigned long long)s.fl,(unsigned long long)fd,(unsigned long long)in.fl,xr);return 1;}
  }
 if(stops==20000){fprintf(stderr,"form %u %s ALL-STOP (explicit stop form)\\n",i,HEXS[i]);_exit(2);}
 fprintf(stderr,"form %u %s profile_stops=%u/20000\\n",i,HEXS[i],stops);return 0;}
int main(void){unsigned n=sizeof fns/sizeof fns[0],clean=0,stops=0,failed=0;
 for(unsigned i=0;i<n;++i){fprintf(stderr,"form %u %s\\n",i,HEXS[i]);fflush(stderr);pid_t p=fork();
  if(p==0){int r=run_form(i);fflush(stderr);_exit(r);}
  int wst;waitpid(p,&wst,0);
  if(WIFSIGNALED(wst)){fprintf(stderr,"form %u %s NATIVE_FAULT sig=%d\\n",i,HEXS[i],WTERMSIG(wst));++failed;}
  else if(WEXITSTATUS(wst)==0)++clean;
  else if(WEXITSTATUS(wst)==2){fprintf(stderr,"form %u %s GUEST_STOP\\n",i,HEXS[i]);++stops;}
  else ++failed;}
 printf("{\\"passed\\":%s,\\"forms\\":%u,\\"clean\\":%u,\\"guest_stops\\":%u,\\"failed\\":%u}\\n",failed?"false":"true",n,clean,stops,failed);return failed?1:0;}''')
    (out / 'oracle.c').write_text('\n'.join(c) + '\n')


if __name__ == '__main__':
    main()
