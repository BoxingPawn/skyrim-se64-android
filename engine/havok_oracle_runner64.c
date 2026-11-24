/* Private corpus runner: independent contained native x86 vs production lift.
 * Build without PIE; generated original bodies/image remain private. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <stddef.h>
#include <ucontext.h>
#include "runtime.h"
#define ARENA_BASE UINT64_C(0x700000000)
#define ARENA_SIZE 65536
#define SENTINEL (ARENA_BASE+UINT64_C(0xff00))
#define IMAGE_BASE UINT64_C(0x140000000)
typedef struct {uint64_t r[16];uint8_t xmm[16][16];uint64_t rip,flags;uint32_t mxcsr,code;} State;
_Static_assert(offsetof(State,mxcsr)==400,"assembly ABI");
State havok_native_state;
uint64_t havok_host_rsp,havok_native_target;
uint32_t havok_host_mx;
extern void havok_native_enter(void),havok_native_capture(void);
extern int havok_body(unsigned,SeCpu*);
extern int havok_dispatch64(SeCpu*,uint64_t) __attribute__((weak));
extern const unsigned havok_count;
extern const uint64_t havok_targets[];
static sigjmp_buf jump;
static volatile sig_atomic_t native_signal;
static void fault(int n,siginfo_t*info,void*context){
 (void)info;ucontext_t*u=context;native_signal=n;
 static const unsigned index[16]={REG_RAX,REG_RCX,REG_RDX,REG_RBX,REG_RSP,REG_RBP,REG_RSI,REG_RDI,REG_R8,REG_R9,REG_R10,REG_R11,REG_R12,REG_R13,REG_R14,REG_R15};
 for(unsigned i=0;i<16;++i)havok_native_state.r[i]=(uint64_t)u->uc_mcontext.gregs[index[i]];
 havok_native_state.rip=(uint64_t)u->uc_mcontext.gregs[REG_RIP];havok_native_state.flags=(uint64_t)u->uc_mcontext.gregs[REG_EFL];
 if(u->uc_mcontext.fpregs){memcpy(havok_native_state.xmm,u->uc_mcontext.fpregs->_xmm,256);havok_native_state.mxcsr=u->uc_mcontext.fpregs->mxcsr;}
 havok_native_state.code=n==SIGFPE?SE_TRAP:SE_MEMORY;siglongjmp(jump,1);
}
static uint64_t random_state;
static int expanded_seeds;
static uint64_t rnd(void){random_state^=random_state<<13;random_state^=random_state>>7;random_state^=random_state<<17;return random_state;}
static uint32_t floatbits(unsigned k,unsigned trial){
 static const uint32_t edge[]={0,0x80000000,1,0x80000001,0x007fffff,0x00800000,0x7f7fffff,0xff7fffff,0x7f800000,0xff800000,0x7fc12345,0x7f812345,0x3f800000,0xbf800000,0x3f800001,0x00800001};
 if(trial>=16&&trial<112)return edge[(k+trial)%16];
 uint32_t sign=(uint32_t)rnd()&0x80000000;return sign|((120+rnd()%16)<<23)|((uint32_t)rnd()&0x7fffff);
}
static uint64_t widebits(unsigned k,unsigned trial){
 static const uint64_t edge[]={0,UINT64_C(0x8000000000000000),1,UINT64_C(0x8000000000000001),UINT64_C(0x000fffffffffffff),UINT64_C(0x0010000000000000),UINT64_C(0x7fefffffffffffff),UINT64_C(0xffefffffffffffff),UINT64_C(0x7ff0000000000000),UINT64_C(0xfff0000000000000),UINT64_C(0x7ff8123456789abc),UINT64_C(0x7ff0123456789abc),UINT64_C(0x3ff0000000000000),UINT64_C(0xbff0000000000000),UINT64_C(0x3ff0000000000001),UINT64_C(0x0010000000000001)};
 return trial<112?edge[(k+trial)%16]:rnd();
}
static void seed(State*s,uint8_t*m,unsigned fn,unsigned trial,uint64_t sentinel){
 unsigned variant=trial%16,layout=(trial/16)%8;
 if(expanded_seeds)trial=((trial/16)*17)%128;
 random_state=UINT64_C(0x534536344841564f)^(uint64_t)fn<<32^trial;
 memset(s,0,sizeof*s);for(unsigned i=0;i<ARENA_SIZE;i+=4){uint32_t v=floatbits(i/4,trial);memcpy(m+i,&v,4);}
 if(trial&32)for(unsigned i=0;i<ARENA_SIZE;i+=8){uint64_t v=widebits(i/8,trial);memcpy(m+i,&v,8);}
 for(unsigned i=0;i<16;++i)s->r[i]=ARENA_BASE+0x1000+(i%4)*0x1000;
 /* Occasionally small integer indices/counts, independent of branch outcomes. */
 if(trial%4==1){s->r[0]=trial%8;s->r[8]=trial%4;s->r[9]=trial%4;}
 if(trial%4==2){s->r[1]=trial%4;s->r[2]=trial%4;}
 /* Preconstruct optional pointer-bearing object/stack layouts. No register or
  * memory repair occurs during either execution. Float-only rows remain too. */
 if(trial%16>=12)for(unsigned i=0x1000;i<0xd000;i+=32){uint64_t ptr=ARENA_BASE+0x1000+((i+0x1000)%0xb000);memcpy(m+i,&ptr,8);}
 if(trial%8>=4)for(unsigned i=8;i<=0x100;i+=8){uint64_t ptr=ARENA_BASE+0x1000+((i/8)%4)*0x1000;memcpy(m+0xe008+i,&ptr,8);}
 s->r[4]=ARENA_BASE+0xe008;s->rip=havok_targets[fn];s->flags=0x202|(rnd()&(ARITH|1024));
 for(unsigned i=0;i<64;++i){uint32_t v=floatbits(i,trial);memcpy((uint8_t*)s->xmm+i*4,&v,4);}
 if(trial&32)for(unsigned i=0;i<32;++i){uint64_t v=widebits(i,trial);memcpy((uint8_t*)s->xmm+i*8,&v,8);}
 if(trial>=112&&trial%4==2)for(unsigned i=0;i<32;++i){uint64_t v=rnd();memcpy((uint8_t*)s->xmm+i*8,&v,8);}
 s->mxcsr=0x1f80|((trial%4)<<13)|((trial/4%2)?0x40:0)|((trial/8%2)?0x8000:0);
 if(trial>=64){
  /* Partial masks and all-unmasked: exercise precise #XM state using Linux's
   * kernel-captured original x86 context, not an invented return. */
  unsigned bit=(trial-64)%7;
  s->mxcsr&=bit<6?~(UINT32_C(1)<<(7+bit)):~UINT32_C(0x1f80);
 }
 if(expanded_seeds){
  /* Sixteen modes share identical initial data/layout. This decouples FP
   * rounding/DAZ/FTZ from random input and tests actual operand overlap. */
  s->mxcsr=(s->mxcsr&~UINT32_C(0xe040))|((variant&3)<<13)|((variant&4)?0x40:0)|((variant&8)?0x8000:0);
  if(s->r[1]<ARENA_BASE||s->r[1]>=ARENA_BASE+ARENA_SIZE)s->r[1]=ARENA_BASE+0x2000;
  if(s->r[2]<ARENA_BASE||s->r[2]>=ARENA_BASE+ARENA_SIZE)s->r[2]=ARENA_BASE+0x3000;
  switch(layout){
   case 1:s->r[1]=s->r[2];break;
   case 2:s->r[1]=s->r[2]+4;break;
   case 3:s->r[1]=s->r[2]-4;break;
   case 4:s->r[1]=s->r[2]+16;break;
   case 5:s->r[1]=s->r[2]-16;break;
   case 6:s->r[1]=s->r[8]=s->r[9]=s->r[2];break;
   case 7:s->r[1]=s->r[2];s->r[8]=s->r[2]+16;s->r[9]=s->r[2]-16;break;
  }
 }
 memcpy(m+0xe008,&sentinel,8);
 /* RET goes to a synthetic arena-resident absolute jump. The return pointer
  * and every byte readable through it are identical in all three engines;
  * never expose the host capture code as guest data. JMP clobbers no state. */
 static const uint8_t stub[6]={0xff,0x25,0,0,0,0};uint64_t capture=(uint64_t)havok_native_capture;
 memcpy(m+0xff00,stub,6);memcpy(m+0xff06,&capture,8);
}
static void pack(State*s,SeCpu*c){memcpy(s->r,c->r,128);memcpy(s->xmm,c->xmm,256);s->rip=c->rip;s->flags=c->flags;s->mxcsr=c->mxcsr;s->code=c->error;}
__attribute__((no_sanitize_address,no_sanitize_undefined,noinline))
static void native_copy(void*d,const void*s,size_t n){volatile unsigned char*o=d;const volatile unsigned char*i=s;while(n--)*o++=*i++;}
static int emit(FILE*f,const void*p,size_t n){return fwrite(p,1,n,f)==n?0:1;}
/* ASan reserves the x86 guest intervals as inaccessible shadow-gap VA.
 * Replace only empty or PROT_NONE reservations in this disposable process;
 * candidate memory always uses separate ASan-visible malloc backing. */
static int mapping_safe(uint64_t lo,uint64_t size){
 FILE*f=fopen("/proc/self/maps","r");if(!f)return 0;char line[512],perms[8];unsigned long long a,b;int safe=1;
 while(fgets(line,sizeof line,f))if(sscanf(line,"%llx-%llx %7s",&a,&b,perms)==3&&lo<b&&a<lo+size){if(perms[0]!='-'||perms[1]!='-'||perms[2]!='-'){safe=0;break;}}
 fclose(f);return safe;
}
int main(int argc,char**argv){
 if(argc!=5){fprintf(stderr,"usage: runner IMAGE OUTPUT TRIALS ONLY_FN(-1 all)\n");return 2;}
 FILE*f=fopen(argv[1],"rb");if(!f)return 3;fseek(f,0,SEEK_END);size_t size=ftell(f);rewind(f);
 size_t mapped=(size+4095)&~(size_t)4095;if(!mapping_safe(IMAGE_BASE,mapped)||!mapping_safe(ARENA_BASE,ARENA_SIZE))return 8;uint8_t*image=mmap((void*)IMAGE_BASE,mapped,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0);
 uint8_t*image_backing=malloc(size);if(image==MAP_FAILED||!image_backing||fread(image_backing,1,size,f)!=size)return 4;native_copy(image,image_backing,size);fclose(f);if(mprotect(image,mapped,PROT_READ|PROT_EXEC))return 5;
 uint8_t*arena=mmap((void*)ARENA_BASE,ARENA_SIZE,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0);if(arena==MAP_FAILED)return 6;
 uint8_t*initial=malloc(ARENA_SIZE),*actual=malloc(ARENA_SIZE),*lift_memory=malloc(ARENA_SIZE);void*alt=malloc(SIGSTKSZ*4);stack_t ss={.ss_sp=alt,.ss_size=SIGSTKSZ*4};sigaltstack(&ss,0);
 struct sigaction sa={.sa_sigaction=fault,.sa_flags=SA_ONSTACK|SA_SIGINFO};sigemptyset(&sa.sa_mask);sigaction(SIGSEGV,&sa,0);sigaction(SIGBUS,&sa,0);sigaction(SIGFPE,&sa,0);sigaction(SIGILL,&sa,0);sigaction(SIGTRAP,&sa,0);sigaction(SIGALRM,&sa,0);
 const char*profile=getenv("HAVOK_ORACLE_SEEDS");expanded_seeds=profile&&!strcmp(profile,"expanded");
 unsigned trials=atoi(argv[3]);int only=atoi(argv[4]);FILE*out=fopen(argv[2],"wb");if(!out)return 7;
 uint64_t header[]={UINT64_C(0x534536344f52434c),SENTINEL,ARENA_SIZE,havok_count,trials};emit(out,header,sizeof header);
 unsigned ok=0,bad=0,skip=0,stops=0;
 for(unsigned fn=0;fn<havok_count;++fn){if(only>=0&&fn!=(unsigned)only)continue;
 unsigned fnok=0,fnbad=0,fnskip=0,fnstop=0;
 for(unsigned trial=0;trial<trials;++trial){
  State in;seed(&in,initial,fn,trial,SENTINEL);havok_native_state=in;havok_native_target=havok_targets[fn];native_copy(arena,initial,ARENA_SIZE);native_signal=0;
  struct itimerval timer={.it_value={.tv_usec=20000}},off={0};
  if(!sigsetjmp(jump,1)){setitimer(ITIMER_REAL,&timer,0);havok_native_enter();}
  setitimer(ITIMER_REAL,&off,0);uint32_t meta[]={fn,trial,(unsigned)native_signal,0};
  if(native_signal&&native_signal!=SIGFPE){++skip;++fnskip;emit(out,meta,sizeof meta);continue;}
  if(!native_signal)havok_native_state.rip=SENTINEL;native_copy(actual,arena,ARENA_SIZE);memcpy(lift_memory,initial,ARENA_SIZE);
  SeCpu c={0};SeRegion regions[]={{IMAGE_BASE,size,image_backing,0},{ARENA_BASE,ARENA_SIZE,lift_memory,1}};c.dispatch=havok_dispatch64;c.regions=regions;c.region_count=2;c.step_limit=100000;c.call_limit=64;c.defined_flags=ARITH;c.flags=in.flags;c.mxcsr=in.mxcsr;c.rip=in.rip;memcpy(c.r,in.r,128);memcpy(c.xmm,in.xmm,256);
  int rc=havok_body(fn,&c);State lifted={0};pack(&lifted,&c);uint64_t mask=UINT64_C(0xffffffff)&~((uint64_t)ARITH&~c.defined_flags);if(native_signal)mask&=~UINT64_C(0x10000); /* RF is kernel exception-delivery metadata. */
  int mismatch=(unsigned)rc!=havok_native_state.code||memcmp(lifted.r,havok_native_state.r,128)||memcmp(lifted.xmm,havok_native_state.xmm,256)||((lifted.flags^havok_native_state.flags)&mask)||lifted.mxcsr!=havok_native_state.mxcsr||lifted.rip!=havok_native_state.rip||memcmp(actual,lift_memory,ARENA_SIZE);
  /* SE_TRAP is a documented pre-delivery profile stop. Native kernel #XM
   * context updates MXCSR; that delivery state is deliberately not claimed.
   * An accepted native exception (rc=0) remains a real mismatch. */
  meta[3]=rc==SE_MEMORY?3:rc?2:mismatch?1:0;
  if(rc==SE_MEMORY){++skip;++fnskip;}else if(rc){++stops;++fnstop;}else if(mismatch){++bad;++fnbad;}else{++ok;++fnok;}
  emit(out,meta,sizeof meta);emit(out,&in,sizeof in);emit(out,&havok_native_state,sizeof in);emit(out,&lifted,sizeof in);emit(out,&mask,8);emit(out,initial,ARENA_SIZE);emit(out,actual,ARENA_SIZE);emit(out,lift_memory,ARENA_SIZE);
 }
 fprintf(stderr,"body=%u target=0x%"PRIx64" equal=%u mismatch=%u stop=%u invalid=%u\n",fn,havok_targets[fn],fnok,fnbad,fnstop,fnskip);fflush(stderr);
 }
 fclose(out);fprintf(stderr,"TOTAL equal=%u mismatch=%u stop=%u invalid=%u\n",ok,bad,stops,skip);return 0;
}
