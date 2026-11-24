/* Private lifted-original differential contract. No game payloads in source. */
#include "native_checksum64.h"
#include <zlib.h>
#include <stdio.h>
#include <inttypes.h>
#include <time.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"checksum contract line %d row %u: %s\n",__LINE__,row,#x);exit(1);}}while(0)
#define INPUT UINT64_C(0x930000000)
#define STACK UINT64_C(0x920000000)
#define CTX UINT64_C(0x940000000)
#define RETURN UINT64_C(0x950000000)
#define CAP (4*1024*1024)
int checksum_original_140a99d10(SeCpu*);
int checksum_candidate_140a99d10(SeCpu*);
int checksum_original_140a81fb0(SeCpu*);
int checksum_candidate_140a81fb0(SeCpu*);
static unsigned row,variant;
static uint64_t random_state=0x1983ba7,observations;
static uint8_t input[CAP+64],context[128],stack[4096];
static uint64_t random64(void){random_state^=random_state<<13;random_state^=random_state>>7;random_state^=random_state<<17;return random_state;}
int se_execution_safepoint_dispatch64(SeCpu*c){(void)c;return 0;}
static int unknown_hook(SeCpu*c){observations=observations*65599+c->rip;return 0;}
static void observer(SeCpu*c,uint64_t a,size_t n,int w,const uint8_t*p){(void)c;observations=observations*65599+a+n+w;for(size_t i=0;i<n;++i)observations=observations*33+p[i];}
static void trace(SeCpu*c,uint64_t a){(void)c;observations=observations*65599+a;}
static uint64_t ns(void){struct timespec t;clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t);return(uint64_t)t.tv_sec*1000000000+t.tv_nsec;}
static unsigned tests,crc_tests,adler_tests;static uint64_t cpu_ns[2],bytes;
static void one(unsigned kind,unsigned n,unsigned alignment,unsigned profile,unsigned timed){
 SeRegion regions[]={{INPUT,sizeof input,input,0},{STACK,sizeof stack,stack,1},{CTX,sizeof context,context,1}};
 for(unsigned i=0;i<sizeof stack;++i)stack[i]=(uint8_t)random64();for(unsigned i=0;i<sizeof context;++i)context[i]=(uint8_t)random64();
 SeCpu initial={.regions=regions,.region_count=3,.step_limit=UINT64_MAX,.flags=random64(),.defined_flags=random64(),.mxcsr=(uint32_t)random64(),.last_error=(uint32_t)random64(),.call_limit=128};
 for(unsigned i=0;i<16;++i)initial.r[i]=random64();for(unsigned i=0;i<sizeof initial.xmm;++i)((uint8_t*)initial.xmm)[i]=(uint8_t)random64();
 initial.r[4]=STACK+sizeof stack-32;memcpy(stack+sizeof stack-32,&(uint64_t){RETURN},8);
 uint32_t seed=kind?1:(uint32_t)random64();memcpy(context+16,&seed,4);
 initial.r[1]=kind?seed:CTX;initial.r[2]=INPUT+alignment;initial.r[8]=n;initial.rip=kind?0x140a81fb0ULL:0x140a99d10ULL;
 SeShadowPlatform64 shadow={.magic=SE_SHADOW_CONTEXT_MAGIC64};SeExecutionTurn turn={.held=1,.quantum=100000000,.next_yield=100000000};
 pthread_rwlock_t gate;CHECK(!pthread_rwlock_init(&gate,NULL));size_t count=3;
 switch(profile){
 case 1:shadow.observer=observer;initial.platform_context=&shadow;break;
 case 2:shadow.trace=trace;initial.platform_context=&shadow;break;
 case 3:initial.step_limit=31;break;
 case 4:initial.safepoint=unknown_hook;break;
 case 5:initial.safepoint=se_execution_safepoint_dispatch64;initial.execution_context=&turn;break;
 case 6:initial.safepoint=se_execution_safepoint_dispatch64;initial.execution_context=&turn;turn.next_yield=30;break;
 case 7:initial.region_gate=&gate;initial.region_count_shared=&count;break;
 case 8:initial.error=SE_TARGET;break;
 case 9:regions[0].size=alignment+n/2;break;
 default:break;
 }
 uint8_t original_stack[sizeof stack],original_context[sizeof context],reference_stack[sizeof stack],reference_context[sizeof context];
 memcpy(original_stack,stack,sizeof stack);memcpy(original_context,context,sizeof context);
 SeCpu a=initial,b=initial;observations=0;errno=EDOM;uint64_t start=ns();
 int rc=kind?checksum_original_140a81fb0(&a):checksum_original_140a99d10(&a);cpu_ns[0]+=ns()-start;
 uint64_t observed=observations;int old_errno=errno;memcpy(reference_stack,stack,sizeof stack);memcpy(reference_context,context,sizeof context);
 memcpy(stack,original_stack,sizeof stack);memcpy(context,original_context,sizeof context);
 observations=0;errno=EDOM;start=ns();int candidate=kind?checksum_candidate_140a81fb0(&b):checksum_candidate_140a99d10(&b);cpu_ns[1]+=ns()-start;
 if(memcmp(&a,&b,sizeof a)){
  const unsigned char*aa=(void*)&a,*bb=(void*)&b;
  for(unsigned i=0;i<sizeof a;++i)if(aa[i]!=bb[i]){fprintf(stderr,"state difference at %u: %02x/%02x; steps=%"PRIu64"/%"PRIu64" rip=%"PRIx64"/%"PRIx64"\n",i,aa[i],bb[i],a.steps,b.steps,a.rip,b.rip);break;}
 }
 CHECK(rc==candidate&&observed==observations&&errno==old_errno&&!memcmp(&a,&b,sizeof a));
 CHECK(!memcmp(stack,reference_stack,sizeof stack)&&!memcmp(context,reference_context,sizeof context));
 if(!rc){CHECK(a.rip==RETURN&&a.r[4]==initial.r[4]+8);
  if(!kind){uint32_t result;memcpy(&result,context+16,4);CHECK(result==((uint32_t)crc32(seed^UINT32_MAX,input+alignment,n)^UINT32_MAX));CHECK(a.r[0]==n);++crc_tests;}
  else{CHECK(a.r[0]==adler32(seed,input+alignment,n));++adler_tests;}
 }
 CHECK(!pthread_rwlock_destroy(&gate));++tests;++row;bytes+=n;(void)timed;
}
int main(int argc,char**argv){
 int defaults=argc>1&&!strcmp(argv[1],"default");if(defaults)CHECK(!unsetenv("SE64_NATIVE_CHECKSUM_LOOPS"));else CHECK(!setenv("SE64_NATIVE_CHECKSUM_LOOPS","1",1));
 for(unsigned i=0;i<sizeof input;++i)input[i]=(uint8_t)random64();
 unsigned lengths[]={0,1,2,15,16,17,31,32,33,255,256,4095,4096,5551,5552,5553,11104,65536,65537};
 for(unsigned k=0;k<2;++k)for(unsigned i=0;i<sizeof lengths/sizeof*lengths;++i)for(unsigned p=0;p<10;++p)one(k,lengths[i],(i+p)%32,p,0);
 for(unsigned i=0;i<512;++i)one(i&1,(unsigned)(random64()%2048),(unsigned)(random64()%32),0,0);
 /* Every complete real BSA compressed and plaintext block is checksummed.
  * nativelib_corpus64.py independently authenticates/decompresses the blocks. */
 unsigned corpus_rows=0;
 if(argc>1&&!defaults){FILE*f=fopen(argv[1],"rb");CHECK(f);for(;;){uint32_t sizes[2];size_t got=fread(sizes,1,sizeof sizes,f);if(!got)break;CHECK(got==sizeof sizes);
  for(unsigned side=0;side<2;++side){CHECK(sizes[side]<=CAP);memset(input,0xa5,sizeof input);CHECK(fread(input+16,1,sizes[side],f)==sizes[side]);for(unsigned k=0;k<2;++k)one(k,sizes[side],16,0,0);}
  ++corpus_rows;
 }CHECK(feof(f)&&!ferror(f)&&!fclose(f));}
 printf("{\"passed\":true,\"whole_state_pairs\":%u,\"crc_zlib_oracles\":%u,\"adler_zlib_oracles\":%u,\"corpus_rows\":%u,\"checked_bytes\":%"PRIu64",\"original_cpu_ns\":%"PRIu64",\"candidate_cpu_ns\":%"PRIu64",\"default_disabled\":%s,\"android_verified\":false}\n",tests,crc_tests,adler_tests,corpus_rows,bytes,cpu_ns[0],cpu_ns[1],defaults?"true":"false");return 0;
}
