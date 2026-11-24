/* Standalone contained HOST three-way replay for fn_capture64.h capsules
 * (plan 0.3 + M1 harness). Not linked into the game; no PE startup/import
 * substitution. havok_capture_replay64.c stays unchanged; this tool shares
 * only its landing-stub trampoline (havok_oracle_native64.S).
 *
 * Ways per row:
 *   native x86  - landing stub installed at the ACTUAL captured caller return
 *                 PC in a private image copy mapped at 0x140000000
 *   Tier-0      - exact canonical bodies from the body bundle
 *                 (SE64_BODY_BUNDLE, runtime pin SE64_REPLAY_RUNTIME)
 *   candidate   - optional .so (argv[7]) exporting
 *                 SeFnBody64 (*se64_nt_lookup64)(uint64_t entry);
 *                 NULL means "no function for that entry".
 *
 * Compared: 16 GPRs, all XMM bytes, RIP, status, MXCSR, defined arithmetic
 * flags (IF excluded; SE64_REPLAY_FLAGS=0 disables flag comparison) and every
 * captured page byte. Rows whose extent dispatched an import are exclusions
 * for replay v1 and classify as invalid(import).
 *
 * usage: fn_replay64 IMAGE RW-SECTIONS CAPTURE OUT.bin [LIMIT] [CANDIDATE.so]
 * classification: 0 equal, 1 mismatch, 2 native-fault, 3 invalid, 4 stop */
#define _GNU_SOURCE
#include "runtime.h"
#include "body_bundle64.h"
#include "crt.h"
#include "acosf64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
#include <dlfcn.h>
#include <time.h>
#define BASE UINT64_C(0x140000000)
#define MAXP 512
#define MAXR (MAXP+64)
#define REPLAY_MAGIC64 UINT64_C(0x5345464e52504c31) /* "SEFNRLP1" */
typedef struct {uint64_t r[16];uint8_t xmm[16][16];uint64_t rip,flags;uint32_t mxcsr,code;} State;
_Static_assert(sizeof(State)==408&&offsetof(State,mxcsr)==400,"native trampoline ABI");
State havok_native_state;uint64_t havok_host_rsp,havok_native_target;uint32_t havok_host_mx;
extern void havok_native_enter(void),havok_native_capture(void);
typedef int (*SeFnBody64)(SeCpu *);
typedef SeFnBody64 (*SeNtLookup64)(uint64_t);
/* Model ways (Tier-0 bundle / dlopen candidate) run under the same itimer as
 * the native way: a candidate with no step accounting on its fast path (the
 * native tier counts no steps; only the driver's turn scheduler bounds it)
 * must not hang the harness. A model-way signal classifies as a stop. */
static sigjmp_buf jump,jump_model;static volatile sig_atomic_t native_signal,model_mode;
static uint64_t bad_address;
static void fault(int n,siginfo_t*info,void*context){
 /* model check FIRST: a model-way signal must not touch the native-way
  * diagnostics (native_signal/bad_address belong to the completed native run) */
 if(model_mode){model_mode=0;siglongjmp(jump_model,1);}
 ucontext_t*u=context;native_signal=n;bad_address=(uint64_t)info->si_addr;
 static const unsigned ix[]={REG_RAX,REG_RCX,REG_RDX,REG_RBX,REG_RSP,REG_RBP,REG_RSI,REG_RDI,REG_R8,REG_R9,REG_R10,REG_R11,REG_R12,REG_R13,REG_R14,REG_R15};
 for(unsigned i=0;i<16;++i)havok_native_state.r[i]=u->uc_mcontext.gregs[ix[i]];
 havok_native_state.rip=u->uc_mcontext.gregs[REG_RIP];havok_native_state.flags=u->uc_mcontext.gregs[REG_EFL];
 if(u->uc_mcontext.fpregs){memcpy(havok_native_state.xmm,u->uc_mcontext.fpregs->_xmm,256);havok_native_state.mxcsr=u->uc_mcontext.fpregs->mxcsr;}
 havok_native_state.code=n==SIGFPE?SE_TRAP:SE_MEMORY;
 siglongjmp(jump,1);
}
__attribute__((no_sanitize_address,no_sanitize_undefined,noinline))
static void cp(void*d,const void*s,size_t n){volatile unsigned char*o=d;const volatile unsigned char*i=s;while(n--)*o++=*i++;}
static int safe(uint64_t lo,uint64_t size){FILE*f=fopen("/proc/self/maps","r");if(!f)return 0;char line[512],p[8];unsigned long long a,b;int ok=lo>=4096&&size&&lo<=UINT64_MAX-size;
 while(ok&&fgets(line,sizeof line,f))if(sscanf(line,"%llx-%llx %7s",&a,&b,p)==3&&lo<b&&a<lo+size&&(p[0]!='-'||p[1]!='-'||p[2]!='-'))ok=0;fclose(f);return ok;}
static const char *runtime_hash="c121d5d98709371553ca9f73505316dd85600a5c17f90d46e642e3b8b1d0c269";
/* Legacy-tolerant Tier-0 loader: current body_bundle64.h refuses bundles
 * without the label API, but pinned Nov-1 perf bundles only export
 * find/runtime. Resolve find64 + runtime directly; every used record still
 * passes the runtime pin and its own image_sha256 pin. */
static void *tier0_module;static SeBodyBundleFind64 tier0_find;static SeBodyBundleRuntime64 tier0_runtime;
static const char tier0_image_pin[]="9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f";
static uint64_t tier0_image_rejects;
static int tier0_load64(void){
 if(tier0_module)return 0;
 const char*path=getenv("SE64_BODY_BUNDLE");if(!path||!*path)return -1;
 fprintf(stderr,"tier0_bundle_open64 path=%s\n",path);
 void*module=dlopen(path,RTLD_NOW|RTLD_LOCAL);if(!module){fprintf(stderr,"tier0_bundle_open_stop64 path=%s error=%s\n",path,dlerror());return -1;}
 void*symbol=dlsym(module,"se_body_bundle_find64");memcpy(&tier0_find,&symbol,sizeof tier0_find);
 symbol=dlsym(module,"se_body_bundle_runtime_sha256");memcpy(&tier0_runtime,&symbol,sizeof tier0_runtime);
 if(!tier0_find||!tier0_runtime){fprintf(stderr,"tier0_bundle_symbol_stop64 path=%s find=%d runtime=%d\n",path,!!tier0_find,!!tier0_runtime);return -1;}
 tier0_module=module;
 {SeBodyBundleCount64 count=NULL;symbol=dlsym(module,"se_body_bundle_count64");memcpy(&count,&symbol,sizeof count);
  fprintf(stderr,"tier0_bundle_loaded64 path=%s entries=%zu runtime_sha256=%s\n",path,count?count():(size_t)0,tier0_runtime());}
 return 0;
}
/* 1 = matched and invoked, 0 = absent target, -1 = load/pin failure. */
static int tier0_call64(SeCpu*c,uint64_t target,int*result){
 if(!tier0_module&&tier0_load64())return 0;
 if(strcmp(tier0_runtime(),runtime_hash)){fprintf(stderr,"tier0_bundle_runtime_stop64 target=0x%llx\n",(unsigned long long)target);return -1;}
 const SeBodyBundleRecord64*r=tier0_find(target);
 if(!r||r->target!=target)return 0;
 if(!r->image_sha256||strcmp(r->image_sha256,tier0_image_pin)){++tier0_image_rejects;return 0;}
 c->rip=target;
 int rc=se_body_guest_invoke64(c,r->entry);
 /* Root bodies built with the tail trampoline return SE_TAIL_PENDING with
  * c->rip = tail target instead of nesting a host frame (runtime.h se_tail).
  * The driver's dispatcher re-dispatches exactly like se_call does; the root
  * invocation must do the same or every function that ENDS in a tail call
  * would classify as a harness stop. Guarded: step limits still apply inside
  * each body, the bound only breaks a pathological non-advancing chain. */
 unsigned guard=0;
 while(rc==SE_TAIL_PENDING&&guard++<1024){
  const SeBodyBundleRecord64*n=tier0_find(c->rip);
  if(!n||n->target!=c->rip){rc=SE_TARGET;break;}
  rc=se_body_guest_invoke64(c,n->entry);
 }
 if(rc==SE_TAIL_PENDING)rc=SE_TARGET;
 *result=rc;return 1;
}
/* Declared import profile (SE64_REPLAY_IMPORTS=1), identical to the havok
 * oracle: GetCurrentThreadId and acosf only; IMPORT-marked rows stay
 * exclusions in v1, so this only serves hand-built diagnostics. */
#define GCT_SLOT UINT64_C(0x141750518)
#define GCT_THUNK UINT64_C(0x7001000840)
#define ACOSF_SLOT UINT64_C(0x141750e38)
#define ACOSF_THUNK UINT64_C(0x7001001f40)
extern void havok_import_acosf(void);
extern void havok_import_gct(void);extern uint32_t havok_import_tid;
static int imports_enabled,gct_valid;static uint32_t gct_tid;
static int dispatch(SeCpu*c,uint64_t t){if(imports_enabled&&gct_valid&&t==GCT_THUNK)return se_crt_return(c,gct_tid);if(imports_enabled&&t==ACOSF_THUNK)return se_acosf_import64(c);int rc=SE_TARGET;int found=tier0_call64(c,t,&rc);return found==1?rc:(c->error=SE_TARGET);}
/* Import-slot plumbing bytes: the native way patches the acosf/GCT IAT slots
 * in its own mapping with HOST thunk pointers so the original code can call
 * them, while Tier-0/candidate keep the guest's slot value and route the call
 * through dispatch. Those 8-byte slots are therefore harness plumbing, not
 * guest state: page comparison skips exactly them (nothing else) and counts
 * the rows where the skip was active. */
static uint64_t import_slot_lo[2],import_slot_hi[2];static unsigned import_slot_n,import_slot_rows;
static void import_slot_ranges64(uint64_t page,unsigned lo[3],unsigned hi[3]){
 unsigned n=0;
 for(unsigned i=0;i<import_slot_n;++i){uint64_t s=import_slot_lo[i],e=import_slot_hi[i];
  if(s<page+4096&&e>page){lo[n]=(unsigned)(s>page?s-page:0);hi[n]=(unsigned)((e-page<4096?e-page:4096));++n;}}
 for(unsigned i=n;i<3;++i)lo[i]=hi[i]=4096; /* sentinels: j<4096 never lands in them */
}
static void import_slot_arm64(int admitted){
 import_slot_n=0;
 if(imports_enabled&&admitted){
  import_slot_lo[import_slot_n]=ACOSF_SLOT;import_slot_hi[import_slot_n]=ACOSF_SLOT+8;++import_slot_n;
  if(gct_valid){import_slot_lo[import_slot_n]=GCT_SLOT;import_slot_hi[import_slot_n]=GCT_SLOT+8;++import_slot_n;}}
}
static void pack(State*s,const SeCpu*c){memcpy(s->r,c->r,128);memcpy(s->xmm,c->xmm,256);s->rip=c->rip;s->flags=c->flags;s->mxcsr=c->mxcsr;s->code=c->error;}
/* first differing field: 0 none, 1..16 GPR, 17..32 XMM register, 33 rip,
 * 34 flags, 35 mxcsr, 36 status, 64 page byte (address in diff_addr) */
static int state_diff(const State*a,const State*b,uint64_t mask){
 for(unsigned i=0;i<16;++i)if(a->r[i]!=b->r[i])return 1+i;
 for(unsigned i=0;i<16;++i)if(memcmp(a->xmm[i],b->xmm[i],16))return 17+i;
 if(a->rip!=b->rip)return 33;
 if((a->flags^b->flags)&mask)return 34;
 if(a->mxcsr!=b->mxcsr)return 35;
 if(a->code!=b->code)return 36;
 return 0;
}
static int state_equal(const State*a,const State*b,uint64_t mask){return !state_diff(a,b,mask);}
static uint8_t *read_file(const char*p,size_t*n){FILE*f=fopen(p,"rb");if(!f)return NULL;fseek(f,0,SEEK_END);long z=ftell(f);if(z<0){fclose(f);return NULL;}*n=(size_t)z;rewind(f);uint8_t*b=malloc(*n?*n:1);if(!b||fread(b,1,*n,f)!=*n){free(b);b=NULL;}fclose(f);return b;}
typedef struct {uint64_t a,readable;uint8_t pre[4096],post[4096],native[4096],tier0[4096],cand[4096];} Page;
typedef struct {uint64_t entry;unsigned equal,mismatch,native_fault,invalid,stop,rows;} Agg;
static int agg_cmp(const void*x,const void*y){const Agg*a=x,*b=y;return a->entry<b->entry?-1:a->entry>b->entry?1:0;}
static const char *field_name(unsigned f){
 static const char *const gpr[]={"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi","r8","r9","r10","r11","r12","r13","r14","r15"};
 if(f>=1&&f<=16)return gpr[f-1];
 if(f>=17&&f<=32){static char b[8];snprintf(b,sizeof b,"xmm%u",f-17);return b;}
 switch(f){case 33:return "rip";case 34:return "flags";case 35:return "mxcsr";case 36:return "status";case 64:return "page";default:return "none";}
}
int main(int argc,char**argv){
 if(argc<5||argc>7){fprintf(stderr,"usage: fn_replay64 IMAGE RW-SECTIONS CAPTURE OUT.bin [LIMIT|CANDIDATE.so] [CANDIDATE.so]\n");return 2;}
 const char*cand_path=NULL;unsigned limit=~0u;
 if(argc>5){const char*s=argv[5];if(strlen(s)>3&&!strcmp(s+strlen(s)-3,".so"))cand_path=s;else limit=strtoul(s,0,0);}
 if(argc>6)cand_path=argv[6];
 size_t image_n,cap_n;uint8_t*image=read_file(argv[1],&image_n),*cap=read_file(argv[3],&cap_n);if(!image||!cap)return 3;size_t map_n=(image_n+4095)&~(size_t)4095;
 if(!safe(BASE,map_n))return 4;uint8_t*m=mmap((void*)BASE,map_n,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0);if(m==MAP_FAILED)return 5;cp(m,image,image_n);
 imports_enabled=getenv("SE64_REPLAY_IMPORTS")&&getenv("SE64_REPLAY_IMPORTS")[0]=='1';
 {const char*r=getenv("SE64_REPLAY_RUNTIME");if(r&&*r)runtime_hash=r;}
 if(getenv("SE64_REPLAY_FLAGS")&&!strcmp(getenv("SE64_REPLAY_FLAGS"),"0"))fprintf(stderr,"flag comparison disabled (SE64_REPLAY_FLAGS=0)\n");
 unsigned long timeout_us=100000;{const char*t=getenv("SE64_REPLAY_TIMEOUT_US");if(t&&strtoul(t,0,0))timeout_us=strtoul(t,0,0);}
 int cand_identity=0;{const char*t=getenv("SE64_REPLAY_CANDIDATE_IDENTITY");if(t&&*t&&strcmp(t,"0"))cand_identity=1;}
 if(imports_enabled){if(GCT_SLOT+8>BASE+image_n||ACOSF_SLOT+8>BASE+image_n)return 11;uint64_t th=GCT_THUNK,ta=ACOSF_THUNK;memcpy(image+GCT_SLOT-BASE,&th,8);memcpy(image+ACOSF_SLOT-BASE,&ta,8);}
 FILE*rw=fopen(argv[2],"r");if(!rw)return 6;uint64_t holes[64][2];unsigned nh=0;
 while(nh<64&&fscanf(rw,"%"SCNx64" %"SCNx64,&holes[nh][0],&holes[nh][1])==2){if(holes[nh][0]<BASE||holes[nh][0]+holes[nh][1]>BASE+map_n)return 7;++nh;}fclose(rw);
 void*alt=malloc(SIGSTKSZ*4);stack_t ss={.ss_sp=alt,.ss_size=SIGSTKSZ*4};if(sigaltstack(&ss,0))return 8;struct sigaction sa={.sa_sigaction=fault,.sa_flags=SA_ONSTACK|SA_SIGINFO};sigemptyset(&sa.sa_mask);int sigs[]={SIGSEGV,SIGBUS,SIGILL,SIGFPE,SIGTRAP,SIGALRM};for(unsigned i=0;i<6;++i)sigaction(sigs[i],&sa,0);
 void*cand=0;SeNtLookup64 lookup=0;
 if(cand_path){cand=dlopen(cand_path,RTLD_NOW|RTLD_LOCAL);if(!cand){fprintf(stderr,"candidate dlopen stop: %s\n",dlerror());return 12;}
  void*sym=dlsym(cand,"se64_nt_lookup64");if(!sym){fprintf(stderr,"candidate exports no se64_nt_lookup64\n");return 12;}memcpy(&lookup,&sym,sizeof lookup);}
 FILE*out=fopen(argv[4],"wb");if(!out)return 9;
 Page*pages=calloc(MAXP,sizeof *pages);SeRegion regions[MAXR];
 Agg*aggs=0;size_t aggs_used=0,aggs_cap=0;
 size_t off=0;unsigned cases=0,class_count[5]={0,0,0,0,0};
 struct timespec t0={0,0};clock_gettime(CLOCK_MONOTONIC,&t0);
 while(off<cap_n&&cases<limit){
  size_t start=off;if(cap_n-off<128+2*sizeof(State))break;
  uint64_t h[16];State pre,post;memcpy(h,cap+off,128);off+=128;memcpy(&pre,cap+off,sizeof pre);off+=sizeof pre;memcpy(&post,cap+off,sizeof post);off+=sizeof post;
  if(h[0]!=UINT64_C(0x5345464e43415031)||h[4]>MAXP){fprintf(stderr,"case=%u bad row header (trailing %zu)\n",cases,cap_n-off);break;}
  unsigned np=(unsigned)h[4];int full=1;
  for(unsigned i=0;i<np;++i){if(cap_n-off<16+4096){full=0;break;}Page*p=&pages[i];memcpy(&p->a,cap+off,8);memcpy(&p->readable,cap+off+8,8);off+=16;memcpy(p->pre,cap+off,4096);off+=4096;if(p->readable){if(cap_n-off<4096){full=0;break;}memcpy(p->post,cap+off,4096);off+=4096;}else memset(p->post,0,4096);}
  if(!full){off=start;break;}
  for(unsigned i=0;i<np;++i)memset(pages[i].native,0,4096),memset(pages[i].tier0,0,4096),memset(pages[i].cand,0,4096);
  ++cases;uint64_t entry=h[2],ret=h[9],rsp=h[10],gs=h[7];
  unsigned result=3;unsigned tier0_rc=SE_TARGET,cand_rc=SE_TARGET,cand_lookup_null=0;int tier0_found=0;
  /* Flags compare ONLY on ARITH bits defined at the capsule's return (h[8]):
   * native raw EFLAGS always carry reserved bits (0x2 etc.) the Tier-0 model
   * never holds, so including ~ARITH compared (and mismatched) every row. */
  State native={0},tier0={0},cand_state={0};uint64_t mask=(getenv("SE64_REPLAY_FLAGS")&&!strcmp(getenv("SE64_REPLAY_FLAGS"),"0"))?0:((uint64_t)ARITH&h[8]);
  uint64_t diff_field=0,diff_pair=0,diff_addr=0,live_cpu=0,live_mem=0;unsigned writes=0;uint64_t first_live=0;uint64_t tier0_steps=0,cand_steps=0;
  int admitted=1,mapped=0,patch_ok=ret>=BASE&&ret<=BASE+image_n-14&&!(h[3]&UINT64_C(1)); /* SE_FN_FLAG_IMPORT64 */
  unsigned nr=0;uint64_t cursor=BASE;
  for(unsigned i=0;i<nh;++i){if(cursor<holes[i][0])regions[nr++]=(SeRegion){cursor,holes[i][0]-cursor,image+cursor-BASE,0};cursor=holes[i][0]+holes[i][1];mprotect((void*)holes[i][0],holes[i][1],PROT_NONE);}
  if(cursor<BASE+image_n)regions[nr++]=(SeRegion){cursor,BASE+image_n-cursor,image+cursor-BASE,0};
  for(unsigned i=0;i<np&&admitted;++i){Page*p=&pages[i];if(p->a&4095){admitted=0;break;}
   if(p->a<BASE||p->a>=BASE+map_n){if(!safe(p->a,4096)){admitted=0;break;}if(mmap((void*)p->a,4096,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0)==MAP_FAILED){admitted=0;break;}}
   else mprotect((void*)p->a,4096,PROT_READ|PROT_WRITE|PROT_EXEC);
   cp((void*)p->a,p->pre,4096);++mapped;}
  if(nr+np>MAXR)admitted=0;
  gct_valid=0;
  if(imports_enabled&&admitted){for(unsigned i=0;i<np;++i)if(pages[i].a==((gs+0x48)&~UINT64_C(4095))){uint64_t v;memcpy(&v,pages[i].pre+((gs+0x48)&4095),8);gct_tid=(uint32_t)v;havok_import_tid=gct_tid;gct_valid=1;}
   if(imports_enabled){uint64_t sa=(uint64_t)havok_import_acosf;mprotect((void*)(ACOSF_SLOT&~UINT64_C(4095)),4096,PROT_READ|PROT_WRITE|PROT_EXEC);cp((void*)ACOSF_SLOT,&sa,8);}
   if(gct_valid){uint64_t st=(uint64_t)havok_import_gct;if(GCT_SLOT>=BASE&&GCT_SLOT+8<=BASE+map_n){mprotect((void*)(GCT_SLOT&~UINT64_C(4095)),4096,PROT_READ|PROT_WRITE|PROT_EXEC);cp((void*)GCT_SLOT,&st,8);}}}
  int native_ok=0;unsigned sig=0;
  if(admitted&&patch_ok){
   mprotect((void*)(ret&~UINT64_C(4095)),8192,PROT_READ|PROT_WRITE|PROT_EXEC);uint8_t original[14];cp(original,(void*)ret,14);uint8_t stub[14]={0xff,0x25};uint64_t dest=(uint64_t)havok_native_capture;memcpy(stub+6,&dest,8);cp((void*)ret,stub,14);
   havok_native_state=pre;havok_native_target=pre.rip;struct itimerval timer={{0,timeout_us}},zero={{0,0}};
   unsigned long old_gs=0;syscall(SYS_arch_prctl,ARCH_GET_GS,&old_gs);syscall(SYS_arch_prctl,ARCH_SET_GS,gs);
   native_signal=0;bad_address=0;
   if(!sigsetjmp(jump,1)){setitimer(ITIMER_REAL,&timer,0);havok_native_enter();native_ok=1;}
   setitimer(ITIMER_REAL,&zero,0);syscall(SYS_arch_prctl,ARCH_SET_GS,old_gs);cp((void*)ret,original,14);
   native=havok_native_state;sig=(unsigned)native_signal;bad_address=(sig?bad_address:0);
   if(native_ok){native.rip=ret;for(unsigned i=0;i<np;++i)cp(pages[i].native,(void*)pages[i].a,4096);}
  }
  if(admitted&&patch_ok&&native_ok){
   /* Tier-0: page overlays backed by private copies, image immutable. */
   SeRegion rr[MAXR];memcpy(rr,regions,nr*sizeof *regions);memmove(rr+np,rr,nr*sizeof *rr);
   for(unsigned i=0;i<np;++i){memcpy(pages[i].tier0,pages[i].pre,4096);rr[i]=(SeRegion){pages[i].a,4096,pages[i].tier0,1};}
   SeCpu c;memset(&c,0,sizeof c);c.regions=rr;c.region_count=nr+np;c.dispatch=dispatch;c.step_limit=4000000;c.call_limit=1024;c.gs_base=gs;c.defined_flags=ARITH;c.flags=pre.flags;c.mxcsr=pre.mxcsr;c.rip=pre.rip;memcpy(c.r,pre.r,128);memcpy(c.xmm,pre.xmm,256);
   struct itimerval mtimer={{0,timeout_us}},mzero={{0,0}};int model_alarm=0;
   tier0_found=0;
   if(!sigsetjmp(jump_model,1)){
    model_mode=1;setitimer(ITIMER_REAL,&mtimer,0);
    tier0_found=tier0_call64(&c,entry,(int*)&tier0_rc)==1;
    if(!tier0_found)tier0_rc=SE_TARGET;
    if(cand_path&&tier0_found&&!tier0_rc){
    SeRegion rc2[MAXR];memcpy(rc2,regions,nr*sizeof *regions);memmove(rc2+np,rc2,nr*sizeof *rc2);
    /* Identity candidates share ONE memory with everything they call: NT bodies
     * dereference guest addresses in the real mapping directly, while their
     * non-NT callees run as Tier-0 bundle bodies THROUGH c2.regions. Pointing
     * those region entries at private overlay buffers (the Tier-0-way layout)
     * splits the memory in two: bubbled callees cannot see the candidate's
     * earlier writes to captured pages, the candidate cannot see theirs, and
     * the post-run harvest (real mapping -> cand buffers) erases every bubbled
     * write from the comparison. Aliasing the entries to the armed real
     * mapping models the publish/reload the runtime does at an NT<->Tier-0
     * sync point and leaves region-based candidates on the overlay layout. */
    for(unsigned i=0;i<np;++i){memcpy(pages[i].cand,pages[i].pre,4096);
     rc2[i]=cand_identity?(SeRegion){pages[i].a,4096,(uint8_t*)(uintptr_t)pages[i].a,1}
                          :(SeRegion){pages[i].a,4096,pages[i].cand,1};}
    SeCpu c2;memset(&c2,0,sizeof c2);c2.regions=rc2;c2.region_count=nr+np;c2.dispatch=dispatch; /* c2 built below */c2.step_limit=4000000;c2.call_limit=1024;c2.gs_base=gs;c2.defined_flags=ARITH;c2.flags=pre.flags;c2.mxcsr=pre.mxcsr;c2.rip=pre.rip;memcpy(c2.r,pre.r,128);memcpy(c2.xmm,pre.xmm,256);
    SeFnBody64 body=lookup?lookup(entry):0;
    if(body){
     /* Candidates come in two memory models. Region-based ones (the dummy
      * forwarder, Tier-0 style) write through c2.regions overlays only.
      * NT candidates execute with IDENTITY memory (native_tier64.h sn_vload/
      * sn_vstore dereference guest addresses directly and ignore c2.regions),
      * so the real mapping IS their memory: arm it with the capsule's
      * pre-state on every captured page (undoing the native run's writes),
      * and after the run harvest their writes from the real mapping into the
      * cand page buffers for the three-way byte comparison. Opt-in via
      * SE64_REPLAY_CANDIDATE_IDENTITY=1 so region-based candidates keep
      * their overlay semantics. Caveat either way: only captured pages are
      * restored between rows, so writes outside the capsule page set persist
      * (true for the native way as well). */
     if(cand_identity)for(unsigned i=0;i<mapped;++i)cp((void*)pages[i].a,pages[i].pre,4096);
     cand_rc=body(&c2);
     /* candidate bodies may tail-pend exactly like bundle bodies */
     unsigned guard=0;
     while(cand_rc==SE_TAIL_PENDING&&guard++<1024){
      SeFnBody64 next=lookup?lookup(c2.rip):0;
      if(!next){cand_lookup_null=1;c2.error=cand_rc=SE_TARGET;break;}
      cand_rc=next(&c2);
     }
     if(cand_rc==SE_TAIL_PENDING){c2.error=cand_rc=SE_TARGET;}
     if(cand_identity)for(unsigned i=0;i<mapped;++i)cp(pages[i].cand,(void*)pages[i].a,4096);
    }else{cand_lookup_null=1;c2.error=cand_rc=SE_TARGET;}
     pack(&cand_state,&c2);cand_steps=c2.steps;mask&=~((uint64_t)ARITH&~c2.defined_flags);
    }
   }else model_alarm=1; /* model way hit a signal: a stop, never a comparison */
   setitimer(ITIMER_REAL,&mzero,0);model_mode=0;
   if(model_alarm){
    if(!tier0_found||tier0_rc)tier0_rc=SE_STEPS;
    if(cand_path&&tier0_found&&!tier0_rc)cand_rc=SE_STEPS;
    fprintf(stderr,"model_alarm64 entry=%#"PRIx64"\n",entry);
   }
   pack(&tier0,&c);tier0_steps=c.steps;mask&=~((uint64_t)ARITH&~c.defined_flags);
  }
  /* memory: three-way comparison anchored on native, then capture-live
   * diagnostics (concurrent-turn writes only affect the live columns) */
  int mem_compare=native_ok&&tier0_found&&!tier0_rc&&(!cand_path||!cand_rc);
  import_slot_arm64(admitted);
  {unsigned slo[3],shi[3];int armed=0;
   for(unsigned i=0;i<np;++i){Page*p=&pages[i];
    import_slot_ranges64(p->a,slo,shi);
    if(slo[0]<shi[0]||slo[1]<shi[1]||slo[2]<shi[2])armed=1;} /* sentinels are lo==hi */
   if(armed&&mem_compare)++import_slot_rows;}
  for(unsigned i=0;i<np;++i){Page*p=&pages[i];unsigned slo[3],shi[3];import_slot_ranges64(p->a,slo,shi);
  for(unsigned j=0;j<4096;++j){
   if((j>=slo[0]&&j<shi[0])||(j>=slo[1]&&j<shi[1])||(j>=slo[2]&&j<shi[2]))continue; /* import-slot plumbing */
   if(mem_compare&&!diff_field){
    if(p->native[j]!=p->tier0[j]){diff_field=64;diff_addr=p->a+j;diff_pair=1;}
    else if(cand_path&&p->native[j]!=p->cand[j]){diff_field=64;diff_addr=p->a+j;diff_pair=2;}}
   if(native_ok&&p->native[j]!=p->pre[j]){++writes;if(!p->readable||p->native[j]!=p->post[j]){live_mem=1;if(!first_live)first_live=p->a+j;}}
  }}
  if(mem_compare){
   int d=state_diff(&native,&tier0,mask);
   if(d&&!diff_field){diff_field=d;diff_pair=1;}
   if(cand_path){int d2=state_diff(&native,&cand_state,mask);if(d2&&!diff_field){diff_field=d2;diff_pair=2;}}
  }
  live_cpu=native_ok&&state_equal(&native,&post,mask);
  if(!admitted||!patch_ok||(h[3]&UINT64_C(1)))result=3;
  /* Incomplete capsules are exclusions too: TRUNC/BUDGET/DEEP (fn_capture64.h
   * flags 2/4/8) mark a row whose page set or extent is NOT complete, so a
   * byte comparison over the captured subset alone would prove nothing. */
  else if(h[3]&UINT64_C(0xe))result=3;
  else if(sig)result=2;
  else if(!tier0_found||tier0_rc||(cand_path&&cand_rc))result=4;
  else result=diff_field?1:0;
  ++class_count[result];
  uint64_t row[24]={REPLAY_MAGIC64,cases-1,entry,h[1],h[3],result,sig,bad_address,tier0_rc,cand_rc,mask,np,diff_field,diff_pair,diff_addr,live_cpu,live_mem,writes,cand_lookup_null,first_live,tier0_steps,cand_steps,ret,rsp};
  fwrite(row,1,sizeof row,out);fwrite(&pre,1,sizeof pre,out);fwrite(&native,1,sizeof native,out);fwrite(&tier0,1,sizeof tier0,out);fwrite(&cand_state,1,sizeof cand_state,out);
  for(unsigned i=0;i<np;++i){fwrite(&pages[i].a,1,8,out);fwrite(pages[i].native,1,4096,out);fwrite(pages[i].tier0,1,4096,out);fwrite(pages[i].cand,1,4096,out);}
  fprintf(stderr,"case=%u entry=%#"PRIx64" result=%u sig=%u tier0_rc=%u cand_rc=%u diff=%s/%llu pair=%llu live_cpu=%llu live_mem=%llu pages=%u\n",
   cases-1,entry,result,sig,tier0_rc,cand_rc,field_name((unsigned)diff_field),(unsigned long long)diff_addr,(unsigned long long)diff_pair,(unsigned long long)live_cpu,(unsigned long long)live_mem,np);
  if(aggs_used==aggs_cap){aggs_cap=aggs_cap?aggs_cap*2:4096;aggs=realloc(aggs,aggs_cap*sizeof *aggs);}aggs[aggs_used++]=(Agg){entry,result==0,result==1,result==2,result==3,result==4,1};
  for(unsigned i=0;i<mapped;++i){uint64_t a=pages[i].a;if(a<BASE||a>=BASE+map_n)munmap((void*)a,4096);else{mprotect((void*)a,4096,PROT_READ|PROT_WRITE|PROT_EXEC);cp((void*)a,image+a-BASE,4096);}}
  for(unsigned i=0;i<nh;++i)mprotect((void*)holes[i][0],holes[i][1],PROT_READ|PROT_WRITE|PROT_EXEC);
 }
 fclose(out);
 struct timespec t1={0,0};clock_gettime(CLOCK_MONOTONIC,&t1);
 double secs=(double)(t1.tv_sec-t0.tv_sec)+(double)(t1.tv_nsec-t0.tv_nsec)/1e9;
 /* summary table (stdout): classification counts, per-entry aggregates */
 printf("rows\t%u\n",cases);
 printf("equal\t%u\n",class_count[0]);
 printf("mismatch\t%u\n",class_count[1]);
 printf("native_fault\t%u\n",class_count[2]);
 printf("invalid\t%u\n",class_count[3]);
 printf("stop\t%u\n",class_count[4]);
 printf("import_slot_rows\t%u\n",import_slot_rows);
 printf("seconds\t%.3f\n",secs);
 if(aggs_used){qsort(aggs,aggs_used,sizeof *aggs,agg_cmp);
  printf("entry\tn\tequal\tmismatch\tnative_fault\tinvalid\tstop\n");size_t i=0;
  while(i<aggs_used){Agg a={aggs[i].entry,0,0,0,0,0,0};size_t j=i;while(j<aggs_used&&aggs[j].entry==a.entry){a.equal+=aggs[j].equal;a.mismatch+=aggs[j].mismatch;a.native_fault+=aggs[j].native_fault;a.invalid+=aggs[j].invalid;a.stop+=aggs[j].stop;a.rows+=aggs[j].rows;++j;}
   printf("%"PRIx64"\t%u\t%u\t%u\t%u\t%u\t%u\n",a.entry,a.rows,a.equal,a.mismatch,a.native_fault,a.invalid,a.stop);i=j;}}
 free(aggs);free(pages);
 fprintf(stderr,"TOTAL rows=%u equal=%u mismatch=%u native_fault=%u invalid=%u stop=%u import_slot_rows=%u trailing_bytes=%zu seconds=%.2f candidate=%s\n",
  cases,class_count[0],class_count[1],class_count[2],class_count[3],class_count[4],import_slot_rows,cap_n-off,secs,cand_path?cand_path:"-");
 return class_count[1]?1:0;
}
