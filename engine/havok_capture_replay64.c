/* Standalone contained HOST oracle for private genuine-call captures.
 * Not linked into the game; no PE startup/import/provider substitution.
 */
#define _GNU_SOURCE
#include "runtime.h"
#include "body_bundle64.h"
#include "crt.h"
#include "acosf64.h"
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <asm/prctl.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>
#include <stddef.h>
#define BASE UINT64_C(0x140000000)
#define MAXP 520
#define MAXR (MAXP+64)
typedef struct {uint64_t r[16];uint8_t xmm[16][16];uint64_t rip,flags;uint32_t mxcsr,code;} State;
_Static_assert(sizeof(State)==408&&offsetof(State,mxcsr)==400,"native trampoline ABI");
State havok_native_state;uint64_t havok_host_rsp,havok_native_target;uint32_t havok_host_mx;
extern void havok_native_enter(void),havok_native_capture(void);
static sigjmp_buf jump;static volatile sig_atomic_t native_signal;
static uint64_t bad_address;
static void fault(int n,siginfo_t*info,void*context){
 ucontext_t*u=context;native_signal=n;bad_address=(uint64_t)info->si_addr;
 static const unsigned ix[]={REG_RAX,REG_RCX,REG_RDX,REG_RBX,REG_RSP,REG_RBP,REG_RSI,REG_RDI,REG_R8,REG_R9,REG_R10,REG_R11,REG_R12,REG_R13,REG_R14,REG_R15};
 for(unsigned i=0;i<16;++i)havok_native_state.r[i]=u->uc_mcontext.gregs[ix[i]];
 havok_native_state.rip=u->uc_mcontext.gregs[REG_RIP];havok_native_state.flags=u->uc_mcontext.gregs[REG_EFL];
 if(u->uc_mcontext.fpregs){memcpy(havok_native_state.xmm,u->uc_mcontext.fpregs->_xmm,256);havok_native_state.mxcsr=u->uc_mcontext.fpregs->mxcsr;}
 havok_native_state.code=n==SIGFPE?SE_TRAP:SE_MEMORY;siglongjmp(jump,1);
}
__attribute__((no_sanitize_address,no_sanitize_undefined,noinline))
static void cp(void*d,const void*s,size_t n){volatile unsigned char*o=d;const volatile unsigned char*i=s;while(n--)*o++=*i++;}
static int safe(uint64_t lo,uint64_t size){FILE*f=fopen("/proc/self/maps","r");if(!f)return 0;char line[512],p[8];unsigned long long a,b;int ok=lo>=4096&&size&&lo<=UINT64_MAX-size;
 while(ok&&fgets(line,sizeof line,f))if(sscanf(line,"%llx-%llx %7s",&a,&b,p)==3&&lo<b&&a<lo+size&&(p[0]!='-'||p[1]!='-'||p[2]!='-'))ok=0;fclose(f);return ok;}
static SeBodyBundleHandle64 bundle;
static const char *runtime_hash="c121d5d98709371553ca9f73505316dd85600a5c17f90d46e642e3b8b1d0c269";
/* Optional declared import profile (SE64_REPLAY_IMPORTS=1): KERNEL32!GetCurrentThreadId (IAT 0x141750518,
 * guest thunk 0x7001000840) returns the TEB ClientId.UniqueThread low dword captured at gs:[0x48] in each row,
 * identically on the native x86 side (IAT patched to a stub in the oracle's private image copy) and on the
 * lifted side (dispatch). Nothing else is modelled; any other import still ends as invalid/stopped. */
#define GCT_SLOT UINT64_C(0x141750518)
#define GCT_THUNK UINT64_C(0x7001000840)
#define ACOSF_SLOT UINT64_C(0x141750e38)
#define ACOSF_THUNK UINT64_C(0x7001001f40)
extern void havok_import_acosf(void);
extern void havok_import_gct(void);extern uint32_t havok_import_tid;
static int imports_enabled,gct_valid;static uint32_t gct_tid;
static int dispatch(SeCpu*c,uint64_t t){if(imports_enabled&&gct_valid&&t==GCT_THUNK)return se_crt_return(c,gct_tid);if(imports_enabled&&t==ACOSF_THUNK)return se_acosf_import64(c);int rc=SE_TARGET;int found=se_body_bundle_call64(&bundle,c,t,runtime_hash,&rc);return found==1?rc:(c->error=SE_TARGET);}
static void pack(State*s,const SeCpu*c){memcpy(s->r,c->r,128);memcpy(s->xmm,c->xmm,256);s->rip=c->rip;s->flags=c->flags;s->mxcsr=c->mxcsr;s->code=c->error;}
static int state_equal(const State*a,const State*b,uint64_t mask){return !memcmp(a->r,b->r,128)&&!memcmp(a->xmm,b->xmm,256)&&a->rip==b->rip&&!((a->flags^b->flags)&mask)&&a->mxcsr==b->mxcsr&&a->code==b->code;}
static uint8_t *read_file(const char*p,size_t*n){FILE*f=fopen(p,"rb");if(!f)return NULL;fseek(f,0,SEEK_END);long z=ftell(f);if(z<0){fclose(f);return NULL;}*n=(size_t)z;rewind(f);uint8_t*b=malloc(*n?*n:1);if(!b||fread(b,1,*n,f)!=*n){free(b);b=NULL;}fclose(f);return b;}
typedef struct {uint64_t a,readable;uint8_t pre[4096],post[4096],native[4096],lift[4096];} Page;
int main(int argc,char**argv){
 if(argc<5){fprintf(stderr,"usage: replay IMAGE CAPTURE ROWS RW-SECTIONS [LIMIT]\n");return 2;}
 size_t image_n,cap_n;uint8_t*image=read_file(argv[1],&image_n),*cap=read_file(argv[2],&cap_n);if(!image||!cap)return 3;size_t map_n=(image_n+4095)&~(size_t)4095;
 if(!safe(BASE,map_n))return 4;uint8_t*m=mmap((void*)BASE,map_n,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0);if(m==MAP_FAILED)return 5;cp(m,image,image_n);
 imports_enabled=getenv("SE64_REPLAY_IMPORTS")&&getenv("SE64_REPLAY_IMPORTS")[0]=='1';
 if(imports_enabled){if(GCT_SLOT+8>BASE+image_n)return 11;uint64_t th=GCT_THUNK,ta=ACOSF_THUNK;if(ACOSF_SLOT+8>BASE+image_n)return 11;memcpy(image+GCT_SLOT-BASE,&th,8);memcpy(image+ACOSF_SLOT-BASE,&ta,8);}
 /* Only initialized immutable image ranges and actual captured pages exist.
  * Never silently seed live mutable .data from the PE's initial bytes. */
 FILE*rw=fopen(argv[4],"r");if(!rw)return 6;uint64_t holes[64][2];unsigned nh=0;
 while(nh<64&&fscanf(rw,"%"SCNx64" %"SCNx64,&holes[nh][0],&holes[nh][1])==2){if(holes[nh][0]<BASE||holes[nh][0]+holes[nh][1]>BASE+map_n)return 7;++nh;}fclose(rw);
 void*alt=malloc(SIGSTKSZ*4);stack_t ss={.ss_sp=alt,.ss_size=SIGSTKSZ*4};if(sigaltstack(&ss,0))return 8;struct sigaction sa={.sa_sigaction=fault,.sa_flags=SA_ONSTACK|SA_SIGINFO};sigemptyset(&sa.sa_mask);int sigs[]={SIGSEGV,SIGBUS,SIGILL,SIGFPE,SIGTRAP,SIGALRM};for(unsigned i=0;i<6;++i)sigaction(sigs[i],&sa,0);
 FILE*out=fopen(argv[3],"wb");if(!out)return 9;Page*pages=calloc(MAXP,sizeof *pages);SeRegion regions[MAXR];size_t off=0;unsigned cases=0,equal=0,bad=0,invalid=0,stop=0;unsigned limit=argc>5?strtoul(argv[5],0,0):~0u;
 while(off<cap_n&&cases<limit){size_t start=off;if(cap_n-off<80+2*sizeof(State))break;uint64_t h[10];State pre,live;memcpy(h,cap+off,80);off+=80;memcpy(&pre,cap+off,sizeof pre);off+=sizeof pre;memcpy(&live,cap+off,sizeof live);off+=sizeof live;
  if(h[0]!=UINT64_C(0x5345504859533031)||h[3]>MAXP)return 10;unsigned np=(unsigned)h[3];int full=1;
  for(unsigned i=0;i<np;++i){if(cap_n-off<16+4096){full=0;break;}Page*p=&pages[i];memcpy(&p->a,cap+off,8);memcpy(&p->readable,cap+off+8,8);off+=16;memcpy(p->pre,cap+off,4096);off+=4096;if(p->readable){if(cap_n-off<4096){full=0;break;}memcpy(p->post,cap+off,4096);off+=4096;}else memset(p->post,0,4096);}
  if(!full){off=start;break;}++cases;unsigned nr=0;uint64_t cursor=BASE;
  for(unsigned i=0;i<nh;++i){if(cursor<holes[i][0])regions[nr++]=(SeRegion){cursor,holes[i][0]-cursor,image+cursor-BASE,0};cursor=holes[i][0]+holes[i][1];mprotect((void*)holes[i][0],holes[i][1],PROT_NONE);}
  if(cursor<BASE+image_n)regions[nr++]=(SeRegion){cursor,BASE+image_n-cursor,image+cursor-BASE,0};
  int admitted=1;unsigned mapped=0;
  for(unsigned i=0;i<np;++i){Page*p=&pages[i];if(p->a&4095){admitted=0;break;}
   if(p->a<BASE||p->a>=BASE+map_n){if(!safe(p->a,4096)){admitted=0;break;}if(mmap((void*)p->a,4096,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0)==MAP_FAILED){admitted=0;break;}}
   else mprotect((void*)p->a,4096,PROT_READ|PROT_WRITE|PROT_EXEC);
   cp((void*)p->a,p->pre,4096);memcpy(p->lift,p->pre,4096);++mapped;
  }
  gct_valid=0;if(imports_enabled&&admitted){for(unsigned i=0;i<np;++i)if(pages[i].a==((h[9]+0x48)&~UINT64_C(4095))){uint64_t v;memcpy(&v,pages[i].pre+((h[9]+0x48)&4095),8);gct_tid=(uint32_t)v;havok_import_tid=gct_tid;gct_valid=1;}
   if(imports_enabled){uint64_t sa=(uint64_t)havok_import_acosf;mprotect((void*)(ACOSF_SLOT&~UINT64_C(4095)),4096,PROT_READ|PROT_WRITE|PROT_EXEC);cp((void*)ACOSF_SLOT,&sa,8);}
   if(gct_valid){uint64_t st=(uint64_t)havok_import_gct;if(GCT_SLOT>=BASE&&GCT_SLOT+8<=BASE+map_n){mprotect((void*)(GCT_SLOT&~UINT64_C(4095)),4096,PROT_READ|PROT_WRITE|PROT_EXEC);cp((void*)GCT_SLOT,&st,8);}}}
  /* Captured overlays take precedence over immutable image regions. */
  if(nr+np>MAXR)admitted=0;memmove(regions+np,regions,nr*sizeof *regions);for(unsigned i=0;i<np;++i)regions[i]=(SeRegion){pages[i].a,4096,pages[i].lift,1};nr+=np;
  uint64_t ret=live.rip;uint8_t original[14];int patch_ok=ret>=BASE&&ret<=BASE+image_n-14;unsigned native_ok=0;State native={0},lifted={0};SeCpu c={0};uint64_t mask=UINT64_C(0xffffffff)&~UINT64_C(0x200)&~((uint64_t)ARITH&~h[8]); /* User-mode POPF cannot change IF; guest IRQ state is outside this arithmetic oracle. */int rc=SE_MEMORY;native_signal=0;bad_address=0;
  if(admitted&&patch_ok){
   /* Terminate at the actual captured caller return. The stack return slot,
    * function bytes and arguments are unchanged. The external 14B landing
    * stub only JMPs to the all-register capture trampoline. */
   mprotect((void*)(ret&~UINT64_C(4095)),8192,PROT_READ|PROT_WRITE|PROT_EXEC);cp(original,(void*)ret,14);uint8_t stub[14]={0xff,0x25};uint64_t dest=(uint64_t)havok_native_capture;memcpy(stub+6,&dest,8);cp((void*)ret,stub,14);
   havok_native_state=pre;havok_native_target=pre.rip;struct itimerval timer={.it_value={.tv_usec=100000}},zero={0};
   unsigned long old_gs=0;syscall(SYS_arch_prctl,ARCH_GET_GS,&old_gs);syscall(SYS_arch_prctl,ARCH_SET_GS,h[9]);
   if(!sigsetjmp(jump,1)){setitimer(ITIMER_REAL,&timer,0);havok_native_enter();native_ok=1;}
   setitimer(ITIMER_REAL,&zero,0);syscall(SYS_arch_prctl,ARCH_SET_GS,old_gs);cp((void*)ret,original,14);
   native=havok_native_state;if(native_ok)native.rip=ret;
   if(native_ok)for(unsigned i=0;i<np;++i)cp(pages[i].native,(void*)pages[i].a,4096);
   c.regions=regions;c.region_count=nr;c.dispatch=dispatch;c.step_limit=4000000;c.call_limit=128;c.gs_base=h[9];c.defined_flags=ARITH;c.flags=pre.flags;c.mxcsr=pre.mxcsr;c.rip=pre.rip;memcpy(c.r,pre.r,128);memcpy(c.xmm,pre.xmm,256);
   rc=dispatch(&c,pre.rip);pack(&lifted,&c);mask&=~((uint64_t)ARITH&~c.defined_flags);
  }
  int mem_equal=1,live_mem=1;uint64_t first_mem=0,first_live=0;unsigned writes=0;
  if(native_ok&&rc==0)for(unsigned i=0;i<np;++i)for(unsigned j=0;j<4096;++j){Page*p=&pages[i];if(p->native[j]!=p->lift[j]){mem_equal=0;if(!first_mem)first_mem=p->a+j;}
   if(p->native[j]!=p->pre[j]){++writes;if(!p->readable||p->native[j]!=p->post[j]){live_mem=0;if(!first_live)first_live=p->a+j;}}}
  int cpu_equal=native_ok&&rc==0&&state_equal(&native,&lifted,mask);int live_equal=native_ok&&state_equal(&native,&live,mask);
  unsigned result=!admitted||!patch_ok||!native_ok?3:rc?2:(!cpu_equal||!mem_equal)?1:0;
  if(result==0)++equal;else if(result==1)++bad;else if(result==2)++stop;else ++invalid;
  uint64_t row[]={UINT64_C(0x5345504859523031),cases-1,h[1],h[2],pre.rip,result,(uint64_t)native_signal,bad_address,(uint64_t)rc,mask,np,first_mem,first_live,(uint64_t)live_equal,(uint64_t)live_mem,writes};
  fwrite(row,1,sizeof row,out);fwrite(&pre,1,sizeof pre,out);fwrite(&native,1,sizeof native,out);fwrite(&lifted,1,sizeof lifted,out);fwrite(&live,1,sizeof live,out);
  for(unsigned i=0;i<np;++i){fwrite(&pages[i].a,1,8,out);fwrite(pages[i].pre,1,4096,out);fwrite(pages[i].native,1,4096,out);fwrite(pages[i].lift,1,4096,out);}
  fprintf(stderr,"case=%u target=%#"PRIx64" result=%u native_signal=%d rc=%d live_cpu=%d live_changed_bytes=%d pages=%u\n",cases-1,pre.rip,result,native_signal,rc,live_equal,live_mem,np);
  for(unsigned i=0;i<mapped;++i){uint64_t a=pages[i].a;if(a<BASE||a>=BASE+map_n)munmap((void*)a,4096);else{mprotect((void*)a,4096,PROT_READ|PROT_WRITE|PROT_EXEC);cp((void*)a,image+a-BASE,4096);}}
 }
 fprintf(stderr,"TOTAL cases=%u equal=%u mismatch=%u stopped=%u invalid=%u trailing_bytes=%zu\n",cases,equal,bad,stop,invalid,cap_n-off);fclose(out);return bad?1:0;
}
