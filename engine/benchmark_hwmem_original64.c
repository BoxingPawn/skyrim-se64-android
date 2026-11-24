/* Isolated original post-prefix kernels. Their private generated translations
 * are not part of this repository. This harness never starts the game. */
#define _GNU_SOURCE
#include "managed_identity64.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/resource.h>
#include <inttypes.h>
#include <zlib.h>
#include <string.h>
#define BASE UINT64_C(0x210000000)
#define PAGE(i) (BASE+((uint64_t)(i)<<16))
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL %d %s\n",__LINE__,#x);exit(1);}}while(0)
static uint64_t ns(void){struct timespec t;clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t);return(uint64_t)t.tv_sec*1000000000+t.tv_nsec;}
static uint64_t faults(void){struct rusage r;getrusage(RUSAGE_SELF,&r);return r.ru_minflt;}
static void put64(uint64_t a,uint64_t v){memcpy((void*)(uintptr_t)a,&v,8);}
static void put32(uint64_t a,uint32_t v){memcpy((void*)(uintptr_t)a,&v,4);}
int main(int argc,char**argv){
 CHECK(argc==7||argc==8);int hwarm=!strcmp(argv[6],"hw");int faultmode=argc==8&&!strcmp(argv[7],"fault");unsigned kernel=strtoul(argv[2],0,0),count=strtoul(argv[3],0,0);uint64_t reps=strtoull(argv[4],0,0);unsigned length=strtoul(argv[5],0,0);CHECK(kernel<3&&count>=8&&count<=4096&&length<=4096&&reps>0);
 void*module=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);CHECK(module);int(*invoke)(SeCpu*,unsigned)=dlsym(module,"bench_original_invoke64");CHECK(invoke);unsigned long long(*body_nslots)(void)=(unsigned long long(*)(void))dlsym(module,"bench_hw_nslots64");
 CHECK(!se_identity_fault_install64());CHECK(!se_identity_start64(1,UINT64_C(0x4000000000)));SeRegion*r=calloc(count,sizeof(*r));CHECK(r);
 for(unsigned i=0;i<count;++i){uint8_t*p=se_identity_alloc64(PAGE(i),4096,PROT_READ|PROT_WRITE);CHECK(p!=MAP_FAILED);memset(p,0,4096);r[i]=(SeRegion){PAGE(i),4096,p,1};}
 uint8_t*data=r[1].data;for(unsigned i=0;i<4096;++i)data[i]=(uint8_t)((i*37+(i>>3))^0x65);
 uint64_t stack=PAGE(2)+4080;put64(stack,UINT64_C(0x140111110));
 /* Independently authored table fixture: 32 colliding keys, last key found. */
 if(kernel==2){put64(PAGE(0),PAGE(count-2));put64(PAGE(0)+64,PAGE(count-1)+128+31*32);put64(PAGE(count-2)+8,31);
  for(unsigned i=0;i<32;++i){uint64_t key=PAGE(count-1)+128+i*32;put32(key+20,0);put64(PAGE(count-2)+16+i*48,i==31?UINT64_MAX:i+1);put64(PAGE(count-2)+24+i*48,key);}
 }
 SeCpu c={.regions=r,.region_count=count,.step_limit=UINT64_MAX,.flags=0x287,.defined_flags=ARITH,.mxcsr=0x1f80};CHECK(!se_identity_bind_cpu64(&c));size_t hw_count=count;if(hwarm){CHECK(!se_hw_arm64(r,&hw_count));SeHwStats64 st;se_hw_stats64(&st);CHECK(st.armed&&st.reason==SE_HW_OK&&st.eligible_slots>0);CHECK(body_nslots&&body_nslots()!=0);/* the body DSO shares the armed table */}
 if(faultmode){ /* body-level fault exactness: the lifted kernel reads past its page into a hole; every semantic profile must stop identically */
  CHECK(kernel<2);length=8000;c.r[1]=kernel==1?1:PAGE(0);c.r[2]=PAGE(1);c.r[8]=length;c.r[4]=stack;c.error=0;
  int rc=invoke(&c,kernel);CHECK(rc==SE_MEMORY&&c.error==SE_MEMORY);
  SeCpu normalized=c;normalized.regions=NULL;normalized.platform_context=NULL;FILE*out=fopen("kernel-state.bin","wb");CHECK(out);CHECK(fwrite(&normalized,sizeof normalized,1,out)==1);for(unsigned i=0;i<count;++i)CHECK(fwrite(r[i].data,4096,1,out)==1);fclose(out);
  SeHwStats64 hst;se_hw_stats64(&hst);
  printf("{\"kernel\":%u,\"regions\":%u,\"fault\":true,\"rip\":%"PRIu64",\"steps\":%"PRIu64",\"cpu_ns\":0,\"loop_minor_faults\":0,\"guest_steps\":%"PRIu64",\"hw_faults\":%"PRIu64"}\n",kernel,count,c.rip,c.steps,c.steps,hst.faults);
  return 0;
 }
 uint64_t total_steps=0,checksum=0,elapsed=0,minor=0;uint32_t expected_crc=UINT32_C(0xffffffff);unsigned rounds=2;
 for(unsigned pass=0;pass<rounds;++pass){
  put32(PAGE(0)+16,UINT32_MAX);expected_crc=UINT32_MAX;checksum=0;c.steps=0;uint64_t before_faults=faults(),begin=ns();
  for(uint64_t i=0;i<(pass?reps:8);++i){c.r[1]=kernel==1?1:PAGE(0);c.r[2]=kernel==2?PAGE(0)+64:PAGE(1);c.r[8]=length;c.r[4]=stack;c.error=0;
   CHECK(!invoke(&c,kernel));CHECK(!c.error&&c.rip==UINT64_C(0x140111110)&&c.r[4]==stack+8);checksum+=c.r[0];
  }
  if(pass){elapsed=ns()-begin;minor=faults()-before_faults;total_steps=c.steps;}
 }
 /* Native zlib is independent of the lifted game routine. Not timed. */
 if(kernel==0){for(uint64_t i=0;i<reps;++i)expected_crc=(uint32_t)crc32(expected_crc^UINT32_MAX,data,length)^UINT32_MAX;CHECK(*(uint32_t*)(r[0].data+16)==expected_crc);CHECK(c.r[0]==length);}
 if(kernel==1)CHECK(c.r[0]==adler32(1,data,length));if(kernel==2)CHECK(c.r[0]==31);
 /* Machine-readable full state and all owned bytes let the runner compare
  * checked/production/candidate, including fields unrelated to the result.
  * Native function pointers/ASLR pointers are replaced only in this dump. */
 SeCpu normalized=c;normalized.regions=NULL;normalized.platform_context=NULL;FILE*out=fopen("kernel-state.bin","wb");CHECK(out);CHECK(fwrite(&normalized,sizeof normalized,1,out)==1);for(unsigned i=0;i<count;++i)CHECK(fwrite(r[i].data,4096,1,out)==1);CHECK(!fclose(out));
 printf("{\"kernel\":%u,\"regions\":%u,\"length\":%u,\"iterations\":%"PRIu64",\"cpu_ns\":%"PRIu64",\"loop_minor_faults\":%"PRIu64",\"guest_steps\":%"PRIu64",\"checksum\":%"PRIu64",\"rax\":%"PRIu64",\"zlib_or_table_oracle\":true}\n",kernel,count,length,reps,elapsed,minor,total_steps,checksum,c.r[0]);
 for(unsigned i=0;i<count;++i)CHECK(!se_identity_release64(r[i].data,4096));free(r);CHECK(!se_identity_finish64());CHECK(!se_identity_fault_remove64());CHECK(!dlclose(module));return 0;
}
