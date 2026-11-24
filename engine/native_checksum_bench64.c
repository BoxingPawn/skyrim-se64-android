/* Bounded, balanced HOST function timing over an authenticated private corpus.
 * No game launch, Android timing, or loading/FPS inference. */
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <inttypes.h>
#include <zlib.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"benchmark:%d %s\n",__LINE__,#x);abort();}}while(0)
int checksum_original_140a99d10(SeCpu*);int checksum_candidate_140a99d10(SeCpu*);
int checksum_original_140a81fb0(SeCpu*);int checksum_candidate_140a81fb0(SeCpu*);
static uint64_t ns(void){struct timespec t;clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t);return(uint64_t)t.tv_sec*1000000000+t.tv_nsec;}
static uint8_t stack[128],context[64];
typedef struct{uint8_t*data;uint32_t bytes;}Block;
int main(int argc,char**argv){CHECK(argc==2);CHECK(!setenv("SE64_NATIVE_CHECKSUM_LOOPS","1",1));Block blocks[64];unsigned count=0;uint64_t bytes=0;
 FILE*f=fopen(argv[1],"rb");CHECK(f);for(;;){uint32_t sizes[2];size_t got=fread(sizes,1,8,f);if(!got)break;CHECK(got==8);
  for(unsigned k=0;k<2;++k){CHECK(count<64&&sizes[k]<=4*1024*1024);Block*b=&blocks[count++];b->bytes=sizes[k];b->data=malloc(b->bytes?b->bytes:1);CHECK(b->data&&fread(b->data,1,b->bytes,f)==b->bytes);bytes+=b->bytes;}}
 CHECK(feof(f)&&!ferror(f)&&!fclose(f));CHECK(count==24);
 SeRegion regions[]={{UINT64_C(0x930000000),0,NULL,0},{UINT64_C(0x920000000),sizeof stack,stack,1},{UINT64_C(0x940000000),sizeof context,context,1}};
 for(unsigned trial=0;trial<10;++trial)for(unsigned kernel=0;kernel<2;++kernel){
  uint64_t total[2]={0},steps[2]={0};
  for(unsigned i=0;i<count;++i){Block*b=&blocks[i];regions[0].size=b->bytes;regions[0].data=b->data;
   SeCpu initial={.regions=regions,.region_count=3,.step_limit=UINT64_MAX,.flags=0x246,.defined_flags=ARITH,.mxcsr=0x1f80,.last_error=1234};
   initial.r[1]=kernel?1:regions[2].base;initial.r[2]=regions[0].base;initial.r[8]=b->bytes;initial.r[4]=regions[1].base+64;initial.rip=kernel?0x140a81fb0ULL:0x140a99d10ULL;
   memcpy(stack+64,&(uint64_t){0x950000000ULL},8);SeCpu states[2];uint32_t crc[2];
   for(unsigned order=0;order<2;++order){unsigned variant=(trial+i)&1?1-order:order;SeCpu*c=&states[variant];*c=initial;memcpy(context+16,&(uint32_t){UINT32_MAX},4);
    uint64_t begin=ns();int rc=kernel?(variant?checksum_candidate_140a81fb0(c):checksum_original_140a81fb0(c)):(variant?checksum_candidate_140a99d10(c):checksum_original_140a99d10(c));total[variant]+=ns()-begin;steps[variant]+=c->steps;
    CHECK(!rc&&!c->error&&c->rip==0x950000000ULL&&c->r[4]==initial.r[4]+8);memcpy(&crc[variant],context+16,4);
    if(kernel)CHECK(c->r[0]==adler32(1,b->data,b->bytes));else CHECK(crc[variant]==((uint32_t)crc32(0,b->data,b->bytes)^UINT32_MAX));
   }
   CHECK(!memcmp(&states[0],&states[1],sizeof(SeCpu))&&crc[0]==crc[1]);
  }
  CHECK(steps[0]==steps[1]);printf("{\"trial\":%u,\"warmup\":%s,\"kernel\":\"%s\",\"blocks\":%u,\"bytes\":%"PRIu64",\"guest_steps\":%"PRIu64",\"original_cpu_ns\":%"PRIu64",\"candidate_cpu_ns\":%"PRIu64",\"whole_state_equal\":true}\n",trial,trial?"false":"true",kernel?"adler":"crc",count,bytes,steps[0],total[0],total[1]);
 }
 for(unsigned i=0;i<count;++i)free(blocks[i].data);return 0;
}
