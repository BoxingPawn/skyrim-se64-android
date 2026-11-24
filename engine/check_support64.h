/* Shared host-side contract harness for the round21 GLM batch: a fixed guest
 * memory map (stack + CRT page), a setup() that puts a real return address on
 * the guest stack with a sentinel LastError, and an ABI-preservation check
 * matching check_file_handles64.c (non-volatile + unrelated registers, flags,
 * MXCSR, XMM, RSP pop). round21:se64-glm-k32res */
#ifndef SE64_CHECK_SUPPORT64_H
#define SE64_CHECK_SUPPORT64_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "abi.h"
#include "win64.h"
#include "crt.h"
#include "heap64.h"
#define require(x)do{if(!(x)){fprintf(stderr,"cs line%d: %s\n",__LINE__,#x);abort();}}while(0)
#define SE_TEST_STACK UINT64_C(0x300000000)
#define SE_TEST_CRT UINT64_C(0x500000000)
#define SE_TEST_HEAPBASE UINT64_C(0x800000000)
#define SE_TEST_RET UINT64_C(0x7000000000)
static uint8_t se_test_stack[8192];static uint8_t se_test_crt_page[4096];
static SeRegion se_test_regions[]={{SE_TEST_STACK,8192,se_test_stack,1},{SE_TEST_CRT,4096,se_test_crt_page,1}};
static SeCpu se_test_setup(void){
 SeCpu c;memset(&c,0,sizeof c);memset(se_test_stack,0,sizeof se_test_stack);memset(se_test_crt_page,0,sizeof se_test_crt_page);
 c.regions=se_test_regions;c.region_count=2;c.flags=2|ARITH;c.defined_flags=ARITH;c.mxcsr=0x7fa0;c.last_error=77;
 for(unsigned i=0;i<16;++i)c.r[i]=UINT64_C(0x0badf00d00000000)+i;
 memset(c.xmm,0x11,sizeof c.xmm);c.r[4]=SE_TEST_STACK+4096;se_store(&c,c.r[4],SE_TEST_RET,8);return c;
}
/* rax_value: -1 (as unsigned) = RAX must differ from before, otherwise the exact RAX. */
/* Set Win64 argument k (RCX,RDX,R8,R9 then stack at RSP+0x28). */
static void se_test_arg(SeCpu*c,unsigned k,uint64_t v){
 static const unsigned regs[4]={1,2,8,9};
 if(k<4)c->r[regs[k]]=v;else se_store(c,c->r[4]+40+(uint64_t)(k-4)*8,v,8);}
static void se_test_args(SeCpu*c,const uint64_t*values,unsigned count){for(unsigned i=0;i<count;++i)se_test_arg(c,i,values[i]);}
/* Copy a narrow ASCII string into guest memory as bytes or UTF-16. */
static uint64_t se_test_ascii(SeCpu*c,const char*text,uint64_t address,int wide){
 for(size_t i=0;;++i){se_store(c,address+(wide?(uint64_t)i*2:(uint64_t)i),wide?(uint16_t)(unsigned char)text[i]:(uint8_t)text[i],wide?2:1);
  if(c->error||!text[i])break;}return address;}
static void se_test_preserved(SeCpu*c,const SeCpu*before,uint64_t rax_value){
 require(c->rip==SE_TEST_RET&&c->r[4]==before->r[4]+8);
 require(c->flags==before->flags&&c->defined_flags==before->defined_flags&&c->mxcsr==before->mxcsr);
 require(!memcmp(c->xmm,before->xmm,sizeof c->xmm));
 if(rax_value==UINT64_MAX)require(c->r[0]!=before->r[0]);else require(c->r[0]==rax_value);
 for(unsigned i=1;i<16;++i)if(i!=4&&i!=1&&i!=2&&i!=8&&i!=9)require(c->r[i]==before->r[i]); /* RCX/RDX/R8/R9 are Win64 volatile */
}
static void se_test_heap(SeHeap*heap,SeCrt*crt){
 crt->base=SE_TEST_CRT;crt->size=4096;crt->cursor=0;crt->invalid_parameter=NULL;
 SeCpu probe=se_test_setup();require(!se_heap_attach(&probe,heap,SE_TEST_HEAPBASE,UINT64_C(1)<<20));
}
/* CPU view bound to an attached heap (its region table includes the base map). */
static SeCpu se_test_heap_setup(SeHeap*heap){SeCpu c=se_test_setup();c.regions=heap->regions;c.region_count=(unsigned)heap->count;return c;}
#endif
