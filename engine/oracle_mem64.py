#!/usr/bin/env python3
"""Extended native-x86 oracle: register-only AND memory ([rax] / [rax+rdx*s+disp]) forms.

Same contract as insn_oracle64.py (one-instruction lifted function vs the same bytes run
natively on random XMM0-15 / RAX / RCX / RDX / MXCSR / seeded EFLAGS states) plus a
256-byte data window: the guest window lives in a SeRegion whose base equals the native
window pointer (so address-valued results compare directly), both windows are seeded
identically and must match afterwards.

Port of the se64-glm-oracleint fixes (merged as 86647ea) to this memory-capable oracle:
* native EFLAGS are seeded from the same random word as the guest (pushq seed; popfq)
  before the instruction, and captured afterwards by pushfq;popq into a real output
  operand. The old revision wrote them into an input-only "m" operand and never seeded
  native flags at all, so flag-consuming forms were compared against host leftovers;
* DF (0x400) is part of the compared mask (0xcd5) and `cld` ends the native block so a
  seeded DF=1 cannot leak into libc string ops (rep stos in malloc/printf);
* every form runs in a fork()ed child with a per-form stderr marker, so a native
  SIGFPE/SIGSEGV/SIGILL or a mismatch is reported per form instead of killing the run
  (the old full-sweep binary died mid-run and lost the rest);
* div/idiv forms get a C-side #DE prediction, now for register AND memory divisors:
  predicted-trap cases must stop the lifted function (rc==SE_TRAP) while the native
  side is skipped;
* untranslated forms never enter the binary and the switch cases / fnmap stay aligned
  with the emitted function table (the old revision enumerated the raw encoding list,
  so any untranslated form shifted every later case).

Usage: oracle_mem64.py ENCJSON OUTDIR [ITER] [only-index,...]
ENCJSON: [{"i":form id,"hex":...,"kind":"reg"|"mem","mn":...,"ops":...}, ...].
Writes untranslated.json / fnmap.json / oracle.c into OUTDIR.
"""
import sys, json
from pathlib import Path
import capstone
from capstone.x86 import X86_OP_REG, X86_OP_MEM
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
            capstone.x86.X86_REG_AL: 'rax',
            capstone.x86.X86_REG_RCX: 'rcx', capstone.x86.X86_REG_ECX: 'rcx', capstone.x86.X86_REG_CX: 'rcx',
            capstone.x86.X86_REG_CL: 'rcx',
            capstone.x86.X86_REG_RDX: 'rdx', capstone.x86.X86_REG_EDX: 'rdx', capstone.x86.X86_REG_DX: 'rdx',
            capstone.x86.X86_REG_DL: 'rdx'}


def trap_case(ins):
    """C statement list deciding native #DE for a div/idiv form, evaluated on `const St*in`.
    Returns None when the divisor location is not one of the sweep's shapes."""
    name = ins.mnemonic.removeprefix('lock ')
    if name not in ('div', 'idiv') or len(ins.operands) != 1:
        return None
    op = ins.operands[0]
    if op.size not in (1, 2, 4, 8):
        return None
    bits = op.size * 8
    mask = hex((1 << bits) - 1) if bits < 64 else '~0ull'
    if op.type == X86_OP_REG:
        field = REGFIELD.get(op.reg)
        if field is None:
            return None
        read = f'uint64_t dv=(in->{field})&{mask};'
    elif op.type == X86_OP_MEM:
        m = op.mem
        base = ins.reg_name(m.base) if m.base else ''
        index = ins.reg_name(m.index) if m.index else ''
        if base != 'rax' or index not in ('', 'rdx'):
            return None
        read = f'uint64_t dv=winval(nwin,in,{m.disp},{m.scale if index == "rdx" else 0},{op.size});'
    else:
        return None
    if name == 'div':
        if bits == 8:
            high = '((in->rax>>8)&0xffu)'
        else:
            high = f'(in->rdx&{hex((1 << bits) - 1)}u)' if bits <= 32 else '(in->rdx)'
        return [read, f'return !dv||{high}>=dv;']
    # idiv: C-side signed division mirrors the guest trap decision
    if bits == 8:
        return [read, 'int16_t dd=(int16_t)(uint16_t)in->rax;int8_t d8=(int8_t)(uint8_t)dv;'
                      'if(!dv)return 1;int32_t q=dd/d8;return q<-128||q>127;']
    if bits == 16:
        return [read, 'int32_t dd=(int32_t)(((uint32_t)(uint16_t)in->rdx<<16)|(uint16_t)in->rax),d16=(int16_t)(uint16_t)dv;'
                      'if(!dv)return 1;int64_t q=dd/d16;return q<-32768||q>32767;']
    if bits == 32:
        return [read, 'int64_t dd=(int64_t)(((uint64_t)(uint32_t)in->rdx<<32)|(uint32_t)in->rax),d32=(int32_t)(uint32_t)dv;'
                      'if(!dv)return 1;if(dd==INT64_MIN&&d32==-1)return 1;int64_t q=dd/d32;return q<-2147483648ll||q>2147483647ll;']
    return [read, 'int64_t d64=(int64_t)dv;if(!dv)return 1;'
                  '__int128 dd=(__int128)((((unsigned __int128)in->rdx)<<64)|(unsigned __int128)in->rax);'
                  'if(dd==(__int128)INT64_MIN&&d64==-1)return 1;__int128 q=dd/d64;'
                  'return q<(__int128)INT64_MIN||q>(__int128)INT64_MAX;']


def main():
    enc = json.load(open(sys.argv[1])); out = Path(sys.argv[2]); out.mkdir(parents=True, exist_ok=True)
    iter_count = int(sys.argv[3]) if len(sys.argv) > 3 else 400
    only = {int(x) for x in sys.argv[4].split(',')} if len(sys.argv) > 4 else None
    enc = [e for e in enc if only is None or e['i'] in only]
    data = bytearray(len(enc) * 32)
    for i, e in enumerate(enc):
        b = bytes.fromhex(e['hex']) + b'\xc3'; data[i * 32:i * 32 + len(b)] = b
    im = Image(bytes(data)); bodies = []; headers = set(); untranslated = []; traps = {}
    for i, e in enumerate(enc):
        f = lift.Function(im, 0x1000 + i * 32, allow_untranslated=True)
        if f.untranslated:
            untranslated.append({'i': e['i'], 'mn': e['mn'], 'ops': e['ops'], 'hex': e['hex'],
                                 'why': sorted(f.untranslated.values())[0]})
            continue
        body = f.emit(); bodies.append((f.name, body, e))
        headers |= {k for k, m in lift.EXTENSION_HEADERS.items() if any(x in body for x in m)}
        ins = im.decode(0x1000 + i * 32)
        g = trap_case(ins)
        if g: traps[len(bodies) - 1] = g
    c = ['#include <stdio.h>', '#include <stdlib.h>', '#include <string.h>', '#include <stdint.h>',
         '#include <unistd.h>', '#include <sys/wait.h>', '#include <limits.h>', '#include <setjmp.h>',
         '#include <signal.h>', '#include "runtime.h"'] + \
        [f'#include "{h}"' for h in sorted(headers)]
    c += [b for _, b, _e in bodies]
    c.append('static int(*const fns[])(SeCpu*)={' + ','.join(n for n, _, _e in bodies) + '};')
    c.append('static const char*const HEXS[]={' + ','.join('"%s"' % e['hex'] for _, _, e in bodies) + '};')
    c.append('static const unsigned char kinds[]={' + ','.join('1' if e['kind'] == 'mem' else '0' for _, _, e in bodies) + '};')
    pre = ('"pushq %7;popfq;ldmxcsr %5;movdqu 0(%4),%%xmm0;movdqu 16(%4),%%xmm1;movdqu 32(%4),%%xmm2;movdqu 48(%4),%%xmm3;'
           'movdqu 64(%4),%%xmm4;movdqu 80(%4),%%xmm5;movdqu 96(%4),%%xmm6;movdqu 112(%4),%%xmm7;'
           'movdqu 128(%4),%%xmm8;movdqu 144(%4),%%xmm9;movdqu 160(%4),%%xmm10;movdqu 176(%4),%%xmm11;'
           'movdqu 192(%4),%%xmm12;movdqu 208(%4),%%xmm13;movdqu 224(%4),%%xmm14;movdqu 240(%4),%%xmm15;')
    post = ('movdqu %%xmm0,0(%4);movdqu %%xmm1,16(%4);movdqu %%xmm2,32(%4);movdqu %%xmm3,48(%4);'
            'movdqu %%xmm4,64(%4);movdqu %%xmm5,80(%4);movdqu %%xmm6,96(%4);movdqu %%xmm7,112(%4);'
            'movdqu %%xmm8,128(%4);movdqu %%xmm9,144(%4);movdqu %%xmm10,160(%4);movdqu %%xmm11,176(%4);'
            'movdqu %%xmm12,192(%4);movdqu %%xmm13,208(%4);movdqu %%xmm14,224(%4);movdqu %%xmm15,240(%4);'
            'stmxcsr %5;pushfq;popq %3;cld"')
    cases = []
    for i, (_, _, e) in enumerate(bodies):
        h = e['hex']
        enc_hex = ','.join('0x' + h[k:k + 2] for k in range(0, len(h), 2))
        cases.append(f'case {i}:__asm__ volatile({pre}.byte {enc_hex};{post}'
                     ':"+a"(s->rax),"+c"(s->rcx),"+d"(s->rdx),"=r"(s->fl):"S"(s->x),"m"(s->mx),"m"(s->mx),"m"(seed):"memory","cc",'
                     '"xmm0","xmm1","xmm2","xmm3","xmm4","xmm5","xmm6","xmm7","xmm8","xmm9","xmm10","xmm11","xmm12","xmm13","xmm14","xmm15");break;')
    c.append('typedef struct{uint8_t x[16][16];uint64_t rax,rcx,rdx,fl;uint32_t mx;}St;')
    c.append('static void native(unsigned i,St*s){uint32_t k=0x1f80;uint64_t seed=s->fl;switch(i){' + ''.join(cases) +
             'default:abort();}__asm__ volatile("ldmxcsr %0"::"m"(k));}')
    trapfn = ('static const uint8_t*nwin;static uint64_t winval(const uint8_t*w,const St*in,int off,int scale,unsigned n)'
              '{uint64_t v=0;for(unsigned j=0;j<n&&j<8;++j)v|=(uint64_t)w[(unsigned)((off+(int)(in->rdx&7)*scale)+j)&255]<<(8*j);return v;}\n')
    trapfn += 'static int trap_predicted(unsigned i,const St*in){switch(i){'
    trapfn += ''.join(f'case {i}:{{' + ' '.join(g) + '}' for i, g in sorted(traps.items()))
    trapfn += 'default:return 0;}}'
    c.append(trapfn)
    c.append('''static uint64_t st=0x1234567887654321u;static uint64_t rnd(void){st^=st<<13;st^=st>>7;st^=st<<17;return st;}
static uint64_t pick64(void){static const uint64_t e[]={0,0x8000000000000000u,1,0x3ff0000000000000u,0xbff0000000000000u,0x41dfffffffc00000u,0xc1e0000000000000u,0x41e0000000000000u,0x7ff0000000000000u,0x7ff8000000000000u,0x000fffffffffffffu,0x3fe0000000000000u,63,64,65,31,32,33,15,16,0x7fffffff,0x80000000u,0x7f800000,0x00800000,0x00000001,0xffffffffu,0x8000000000000001u};uint64_t r=rnd();return (r&3)?rnd():e[(r>>2)%(sizeof e/8)];}
static uint8_t gbuf[256]__attribute__((aligned(64)));static uint8_t nbuf[256]__attribute__((aligned(64)));
static sigjmp_buf sj;static volatile sig_atomic_t njump;
static void fault_catch(int sig){njump=sig;siglongjmp(sj,1);}
static void install_catch(void){struct sigaction sa;memset(&sa,0,sizeof sa);sa.sa_handler=fault_catch;sa.sa_flags=SA_NODEFER;
 sigaction(SIGSEGV,&sa,0);sigaction(SIGBUS,&sa,0);sigaction(SIGILL,&sa,0);sigaction(SIGFPE,&sa,0);sigaction(SIGTRAP,&sa,0);}
static const uint32_t prof[]={0x1f80,0x1fc0,0x9f80,0x9fc0,0x3f80,0x5f80,0x7f80,0xdfc0}; /* all exceptions masked: an unmasked native fault would SIGFPE */
/* returns 0=clean 1=mismatch/guest-fault 2=guest-explicit-stop; DF must stay inside the block (cld) */
static int run_form(unsigned i){static uint8_t stack[256];const uint64_t S=0x600000000ull;const uint64_t G=(uint64_t)nbuf;
 for(unsigned k=0;k<__ITER__;++k){St s;for(unsigned r=0;r<16;++r)for(unsigned q=0;q<2;++q){uint64_t v=pick64();memcpy(s.x[r]+8*q,&v,8);}
  s.rax=pick64();s.rcx=pick64();s.rdx=pick64();s.mx=prof[rnd()%8];s.fl=0x202|(rnd()&0xcd5) /* CF PF AF ZF SF DF OF */;int ismem=kinds[i];
  for(unsigned b=0;b<256;b+=8){uint64_t v=pick64();memcpy(gbuf+b,&v,8);memcpy(nbuf+b,&v,8);}
  if(ismem){s.rax=G;s.rdx=rnd()%8;}
  St in=s;nwin=nbuf;
  SeRegion regs[2];regs[0].base=S;regs[0].size=sizeof stack;regs[0].data=stack;regs[0].writable=1;
  regs[1].base=G;regs[1].size=sizeof gbuf;regs[1].data=gbuf;regs[1].writable=1;
  SeCpu c={0};c.regions=regs;c.region_count=2;c.step_limit=UINT64_MAX;c.mxcsr=in.mx;c.flags=in.fl;
  for(unsigned r=0;r<16;++r)memcpy(c.xmm[r],in.x[r],16);c.r[0]=ismem?G:in.rax;c.r[1]=in.rcx;c.r[2]=ismem?(in.rdx&7):in.rdx;c.r[4]=S+128;se_store(&c,S+128,0x7000000000ull,8);
  int rc=fns[i](&c);
  if(trap_predicted(i,&in)){if(rc){if(rc==SE_TRAP)continue;fprintf(stderr,"form %u %s case %u: guest rc=%d on predicted #DE\\n",i,HEXS[i],k,rc);return 1;}fprintf(stderr,"form %u %s case %u: guest OK on predicted #DE (native faults)\\n",i,HEXS[i],k);return 1;}
  /* A native #GP/#PF (e.g. an alignment-required SSE operand at rdx*s+disp) is an
   * expected outcome: the lifted form must stop for the same reason (SE_ALIGNMENT /
   * SE_MEMORY). Catch it instead of letting the child die, and reset FP/DF state. */
  njump=0;
  if(sigsetjmp(sj,0)==0)native(i,&s);
  if(njump){__asm__ volatile("cld");{uint32_t k2=0x1f80;__asm__ volatile("ldmxcsr %0"::"m"(k2));__asm__ volatile("fninit");}
   if(!rc){fprintf(stderr,"form %u %s case %u: native faulted (sig=%d) but guest rc=0\\n",i,HEXS[i],k,(int)njump);return 1;}
   continue;}
  if(rc){uint32_t raised=(s.mx&~in.mx)&0x3f;if(rc==SE_TRAP&&(raised&~(in.mx>>7)))continue;fprintf(stderr,"form %u %s case %u: guest stop rc=%d\\n",i,HEXS[i],k,rc);return 2;}
  {uint64_t erax=s.rax;int bad=memcmp(c.xmm,s.x,sizeof s.x)||c.r[0]!=erax||c.r[1]!=s.rcx||c.r[2]!=s.rdx||c.mxcsr!=s.mx||((c.flags^s.fl)&c.defined_flags&0xcd5);
  if(ismem&&memcmp(gbuf,nbuf,256))bad=1;
  if(bad){uint64_t fd=(c.flags^s.fl)&c.defined_flags&0xcd5;unsigned xr;for(xr=0;xr<16;++xr)if(memcmp(c.xmm[xr],s.x[xr],16))break;
   fprintf(stderr,"form %u %s mismatch case %u: rax %llx/%llx rcx %llx/%llx rdx %llx/%llx mx %x/%x fl %llx/%llx (dif %llx) in.fl %llx xmm%u\\n",i,HEXS[i],k,(unsigned long long)c.r[0],(unsigned long long)s.rax,(unsigned long long)c.r[1],(unsigned long long)s.rcx,(unsigned long long)c.r[2],(unsigned long long)s.rdx,c.mxcsr,s.mx,(unsigned long long)c.flags,(unsigned long long)s.fl,(unsigned long long)fd,(unsigned long long)in.fl,xr);return 1;}}
  }return 0;}
int main(void){unsigned n=sizeof fns/sizeof fns[0],clean=0,stops=0,failed=0;
 for(unsigned i=0;i<n;++i){fprintf(stderr,"form %u %s\\n",i,HEXS[i]);fflush(stderr);pid_t p=fork();
  if(p==0){install_catch();int r=run_form(i);fflush(stderr);_exit(r);}
  int wst;waitpid(p,&wst,0);
  if(WIFSIGNALED(wst)){fprintf(stderr,"form %u %s NATIVE_FAULT sig=%d\\n",i,HEXS[i],WTERMSIG(wst));++failed;}
  else if(WEXITSTATUS(wst)==0)++clean;
  else if(WEXITSTATUS(wst)==2){fprintf(stderr,"form %u %s GUEST_STOP\\n",i,HEXS[i]);++stops;}
  else ++failed;}
 printf("{\\"passed\\":%s,\\"forms\\":%u,\\"clean\\":%u,\\"guest_stops\\":%u,\\"failed\\":%u}\\n",failed?"false":"true",n,clean,stops,failed);return failed?1:0;}'''.replace('__ITER__', str(iter_count)))
    (out / 'oracle.c').write_text('\n'.join(c) + '\n')
    json.dump(untranslated, open(out / 'untranslated.json', 'w'), indent=0)
    json.dump([{'fn': j, 'i': e['i'], 'mn': e['mn'], 'ops': e['ops'], 'kind': e['kind'], 'hex': e['hex']}
               for j, (_n, _b, e) in enumerate(bodies)],
              open(out / 'fnmap.json', 'w'), indent=0)
    print(json.dumps({'translated': len(bodies), 'untranslated': len(untranslated), 'traps': len(traps)}))


if __name__ == '__main__':
    main()
