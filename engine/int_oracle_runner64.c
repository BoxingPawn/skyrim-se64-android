/* Private INTEGER corpus runner: contained native x86 vs production lift.
 * Same row/compare contract as havok_oracle_runner64.c; the state generator
 * is integer-edge biased: ASCII string islands, small-int tables, integer
 * edge constants, CL shift-count sweep, carry flag patterns and packed
 * integer SIMD bits. Build without PIE; private corpus only. */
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
static uint64_t rnd(void){random_state^=random_state<<13;random_state^=random_state>>7;random_state^=random_state<<17;return random_state;}
static const uint64_t EDGE[]={
 0,1,2,3,4,7,8,15,16,31,32,63,64,127,128,255,256,0x7fff,0x8000,0xffff,
 UINT64_C(0x7fffffff),UINT64_C(0x80000000),UINT64_C(0xffffffff),
 UINT64_C(0x5555555555555555),UINT64_C(0x0f0f0f0f0f0f0f0f),UINT64_C(0x00ff00ff00ff00ff),
 UINT64_C(0x7fffffffffffffff),UINT64_C(0x8000000000000000),UINT64_C(0xffffffffffffffff),
 UINT64_C(0x0000000100000001),UINT64_C(0xffffffff00000000)};
static uint64_t edge(unsigned k,unsigned trial){return EDGE[(k+trial*7)%30];}
static void strings(uint8_t*m,unsigned trial){
 /* ASCII islands: mixed case/digit/punct runs, NUL terminated, some empty. */
 static const char alpha[]="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.'()[]{} \t";
 unsigned off=0x1000;
 for(unsigned i=0;i<24&&off<0x6000;++i){
  unsigned len=(unsigned)(rnd()%(trial%8==0?120:40));
  for(unsigned j=0;j<len;++j)m[off+j]=(uint8_t)alpha[rnd()%(sizeof alpha-1)];
  m[off+len]=0;off+=len+1+(unsigned)(rnd()%3);
 }
}
static void seed(State*s,uint8_t*m,unsigned fn,unsigned trial,uint64_t sentinel){
 random_state=UINT64_C(0x534536344e544547)^(uint64_t)fn<<32^trial*UINT64_C(0x9e3779b97f4a7c15);
 memset(s,0,sizeof*s);for(unsigned i=0;i<ARENA_SIZE;i+=8){uint64_t v=rnd();memcpy(m+i,&v,8);}
 strings(m,trial);
 /* Small-int flag/index tables. */
 if(trial%2==0)for(unsigned i=0x6000;i<0x8000;i+=4){uint32_t v=(uint32_t)edge(i/4,trial);memcpy(m+i,&v,4);}
 /* Preconstructed pointer-bearing object/stack layouts; never repaired. */
 if(trial%16>=12)for(unsigned i=0x1000;i<0xd000;i+=32){uint64_t ptr=ARENA_BASE+0x1000+((i+0x1000)%0xb000);memcpy(m+i,&ptr,8);}
 if(trial%8>=4)for(unsigned i=8;i<=0x100;i+=8){uint64_t ptr=ARENA_BASE+0x1000+((i/8)%4)*0x1000;memcpy(m+0xe008+i,&ptr,8);}
 for(unsigned i=0;i<16;++i)s->r[i]=ARENA_BASE+0x1000+(i%4)*0x1000;
 s->r[4]=ARENA_BASE+0xe008;
 /* Integer edge values across argument/scratch registers by trial class. */
 if(trial%4==1){for(unsigned i=0;i<16;++i)if(i!=4)s->r[i]=edge(i,trial);}
 if(trial%4==2){s->r[0]=edge(0,trial);s->r[1]=edge(1,trial);s->r[2]=edge(2,trial);s->r[3]=edge(3,trial);}
 /* CL shift-count sweep 0..255 (also covers 64/65 mod behaviour). */
 if(trial%8==3)s->r[1]=(s->r[1]&~UINT64_C(0xff))|((trial*37+fn)&0xff);
 /* Division-friendly pairs incl. INT_MIN/-1 style edges. */
 if(trial%8==5){uint64_t d=edge(trial,trial);s->r[0]=UINT64_C(0x8000000000000000);s->r[2]=d;}
 s->rip=havok_targets[fn];
 s->flags=0x202|(rnd()&(ARITH|1024));
 if(trial%3==0)s->flags|=0x001; /* CF */
 if(trial%3==1)s->flags&=~(uint64_t)0x001;
 if(trial%5==0)s->flags|=0x004; /* ZF */
 /* Packed integer SIMD bits; no float encodings are required. */
 for(unsigned i=0;i<32;++i){uint64_t v=rnd();memcpy((uint8_t*)s->xmm+i*8,&v,8);}
 if(trial%4==0)for(unsigned i=0;i<32;++i){uint64_t v=edge(i,trial);memcpy((uint8_t*)s->xmm+i*8,&v,8);}
 if(trial%8==6){memset(s->xmm,0,sizeof s->xmm);}
 if(trial%8==7){memset(s->xmm,0xff,sizeof s->xmm);}
 /* ASCII quads for SSE string compares. */
 if(trial%16==9)for(unsigned i=0;i<16;++i)for(unsigned j=0;j<16;++j)s->xmm[i][j]=(uint8_t)('a'+((i*16+j+trial)%26));
 s->mxcsr=0x1f80;
 memcpy(m+0xe008,&sentinel,8);
 static const uint8_t stub[6]={0xff,0x25,0,0,0,0};uint64_t capture=(uint64_t)havok_native_capture;
 memcpy(m+0xff00,stub,6);memcpy(m+0xff06,&capture,8);
}
static void pack(State*s,SeCpu*c){memcpy(s->r,c->r,128);memcpy(s->xmm,c->xmm,256);s->rip=c->rip;s->flags=c->flags;s->mxcsr=c->mxcsr;s->code=c->error;}
__attribute__((no_sanitize_address,no_sanitize_undefined,noinline))
static void native_copy(void*d,const void*s,size_t n){volatile unsigned char*o=d;const volatile unsigned char*i=s;while(n--)*o++=*i++;}
static int emit(FILE*f,const void*p,size_t n){return fwrite(p,1,n,f)==n?0:1;}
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
 struct sigaction sa={.sa_sigaction=fault,.sa_flags=SA_ONSTACK|SA_SIGINFO};sigemptyset(&sa.sa_mask);sigaction(SIGSEGV,&sa,0);sigaction(SIGBUS,&sa,0);sigaction(SIGFPE,&sa,0);sigaction(SIGILL,&sa,0);sigaction(SIGALRM,&sa,0);sigaction(SIGTRAP,&sa,0);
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
   SeCpu c={0};SeRegion regions[]={{IMAGE_BASE,size,image_backing,0},{ARENA_BASE,ARENA_SIZE,lift_memory,1}};c.regions=regions;c.region_count=2;c.step_limit=100000;c.call_limit=64;c.defined_flags=ARITH;c.flags=in.flags;c.mxcsr=in.mxcsr;c.rip=in.rip;memcpy(c.r,in.r,128);memcpy(c.xmm,in.xmm,256);
   int rc=havok_body(fn,&c);State lifted={0};pack(&lifted,&c);uint64_t mask=UINT64_C(0xffffffff)&~((uint64_t)ARITH&~c.defined_flags);if(native_signal)mask&=~UINT64_C(0x10000);
   int mismatch=(unsigned)rc!=havok_native_state.code||memcmp(lifted.r,havok_native_state.r,128)||memcmp(lifted.xmm,havok_native_state.xmm,256)||((lifted.flags^havok_native_state.flags)&mask)||lifted.mxcsr!=havok_native_state.mxcsr||lifted.rip!=havok_native_state.rip||memcmp(actual,lift_memory,ARENA_SIZE);
   meta[3]=rc==SE_MEMORY?3:rc?2:mismatch?1:0;
   if(rc==SE_MEMORY){++skip;++fnskip;}else if(rc){++stops;++fnstop;}else if(mismatch){++bad;++fnbad;}else{++ok;++fnok;}
   emit(out,meta,sizeof meta);emit(out,&in,sizeof in);emit(out,&havok_native_state,sizeof in);emit(out,&lifted,sizeof in);emit(out,&mask,8);emit(out,initial,ARENA_SIZE);emit(out,actual,ARENA_SIZE);emit(out,lift_memory,ARENA_SIZE);
  }
  fprintf(stderr,"body=%u target=0x%"PRIx64" equal=%u mismatch=%u stop=%u invalid=%u\n",fn,havok_targets[fn],fnok,fnbad,fnstop,fnskip);fflush(stderr);
 }
 fclose(out);fprintf(stderr,"TOTAL equal=%u mismatch=%u stop=%u invalid=%u\n",ok,bad,stops,skip);return 0;
}
