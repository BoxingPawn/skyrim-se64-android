/* Opt-in body boundary capture. Capture files contain private guest state; use
 * SE64_SHADOW_FILE only with a private workspace path. */
#ifndef SE64_SHADOW64_H
#define SE64_SHADOW64_H
#include "runtime.h"
#include "body_abi64.h"
#include "region_epoch64.h"
#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* hwmem64: raw scalar hits bypass memory observers, so an observer/trace window
 * suspends the hardware-checked profile (no-op when managed_identity64.c is not linked). */
#ifdef __cplusplus
extern "C" {
#endif
void se_hw_suspend64(void) __attribute__((weak));
void se_hw_resume64(void) __attribute__((weak));
#ifdef __cplusplus
}
#endif
static inline void se_hw_suspend_weak64(void){if(se_hw_suspend64)se_hw_suspend64();}
static inline void se_hw_resume_weak64(void){if(se_hw_resume64)se_hw_resume64();}

#define SE_SHADOW_PAGE64 4096u
#define SE_SHADOW_MAX_PAGES64 8192u
#define SE_SHADOW_MAX_TRACE64 2000000u
typedef struct {uint64_t address;uint32_t size,reserved;uint8_t before[SE_SHADOW_PAGE64],after[SE_SHADOW_PAGE64],written[SE_SHADOW_PAGE64];} SeShadowImportPage64;
typedef struct {
 uint64_t address; uint32_t size,write_seen; uint8_t before[SE_SHADOW_PAGE64],written[SE_SHADOW_PAGE64];
} SeShadowPage64;
typedef struct SeShadowImport64 {uint64_t target;SeCpu before,after;SeShadowImportPage64*pages;unsigned page_count,page_capacity;} SeShadowImport64;
typedef struct {uint64_t pc,state_hash;} SeShadowTrace64;
typedef struct {
 SeCpu *cpu; SeRegion *regions; size_t region_count; unsigned count;
 SeShadowPage64 *pages; int failed;
 SeShadowImport64 *imports; unsigned import_count,import_capacity;
 SeShadowTrace64 *trace; unsigned trace_count,trace_capacity,trace_stride,trace_seen; int trace_truncated;unsigned active_import;
 int (*original_dispatch)(SeCpu *,uint64_t);
} SeShadow64;
typedef struct {
 char magic[8]; uint32_t version,page_size,page_count,import_count,trace_count,trace_stride,trace_truncated;
 uint64_t target; SeCpu cpu_before,cpu_after;
} SeShadowFileHeader64;
typedef struct {uint64_t address;uint32_t size,write_seen;} SeShadowPageHeader64;
typedef struct {uint64_t target;SeCpu before,after;uint32_t page_count,reserved;} SeShadowImportRecord64;
typedef struct {uint64_t pc,state_hash;} SeShadowTraceRecord64;
static inline uint64_t se_shadow_state_hash64(const SeCpu*c){
 uint64_t h=UINT64_C(1469598103934665603);const uint8_t*parts[]={(const uint8_t*)c->r,(const uint8_t*)&c->flags,(const uint8_t*)c->xmm,(const uint8_t*)&c->mxcsr};const size_t sizes[]={sizeof(c->r),sizeof(c->flags),sizeof(c->xmm),sizeof(c->mxcsr)};
 for(unsigned j=0;j<4;++j)for(size_t i=0;i<sizes[j];++i){h^=parts[j][i];h*=UINT64_C(1099511628211);}return h;
}
static inline void se_shadow_trace_observe64(SeCpu*c,uint64_t pc){
 SeShadowPlatform64*platform=se_shadow_platform64(c);SeShadow64*s=platform?(SeShadow64*)platform->observer_state:NULL;if(!s||s->cpu!=c)return;
 unsigned stride=s->trace_stride?s->trace_stride:1;if((s->trace_seen++%stride)!=0)return;
 if(s->trace_count>=SE_SHADOW_MAX_TRACE64){s->trace_truncated=1;return;}
 if(s->trace_count==s->trace_capacity){unsigned cap=s->trace_capacity?s->trace_capacity*2:4096;if(cap>SE_SHADOW_MAX_TRACE64)cap=SE_SHADOW_MAX_TRACE64;void*p=realloc(s->trace,(size_t)cap*sizeof(*s->trace));if(!p){s->trace_truncated=1;return;}s->trace=p;s->trace_capacity=cap;}
 s->trace[s->trace_count++]=(SeShadowTrace64){pc,se_shadow_state_hash64(c)};
}
static inline void se_shadow_observe64(SeCpu*c,uint64_t address,size_t size,int write,const uint8_t*host){
 SeShadowPlatform64*platform=se_shadow_platform64(c);
 SeShadow64*s=platform?(SeShadow64*)platform->observer_state:NULL;
 if(!s||s->cpu!=c||s->failed||!size)return;
 uint64_t end=address+(uint64_t)size;if(end<address){s->failed=1;return;}
 uint64_t page=address&~(uint64_t)(SE_SHADOW_PAGE64-1);
 while(page<end){unsigned i;for(i=0;i<s->count&&s->pages[i].address!=page;++i){}
  if(i==s->count){if(s->count>=SE_SHADOW_MAX_PAGES64){s->failed=1;return;}
   SeRegion*r=NULL;for(size_t j=0;j<s->region_count;++j){if(page>=s->regions[j].base&&page-s->regions[j].base<s->regions[j].size){r=&s->regions[j];break;}}
   if(!r){s->failed=1;return;}uint64_t off=page-r->base;size_t n=(size_t)(r->size-off);if(n>SE_SHADOW_PAGE64)n=SE_SHADOW_PAGE64;
   SeShadowPage64*p=&s->pages[s->count++];p->address=page;p->size=(uint32_t)n;p->write_seen=0;memcpy(p->before,r->data+off,n);
  }
  if(write)s->pages[i].write_seen=1;
  if(write){uint64_t lo=address>page?address:page,hi=end<page+SE_SHADOW_PAGE64?end:page+SE_SHADOW_PAGE64;memset(s->pages[i].written+(lo-page),1,(size_t)(hi-lo));}
  if(write&&s->active_import!=UINT_MAX&&s->active_import<s->import_count){SeShadowImport64*imp=&s->imports[s->active_import];unsigned k;for(k=0;k<imp->page_count&&imp->pages[k].address!=page;++k){}if(k==imp->page_count){if(imp->page_count>=256){s->failed=1;return;}if(k==imp->page_capacity){unsigned cap=imp->page_capacity?imp->page_capacity*2:4;SeShadowImportPage64*q=realloc(imp->pages,(size_t)cap*sizeof(*q));if(!q){s->failed=1;return;}imp->pages=q;imp->page_capacity=cap;}uint8_t*page_data=NULL;for(size_t j=0;j<s->region_count;++j)if(page>=s->regions[j].base&&page-s->regions[j].base<s->regions[j].size){page_data=s->regions[j].data+(page-s->regions[j].base);break;}if(!page_data){s->failed=1;return;}SeShadowImportPage64*q=&imp->pages[imp->page_count++];memset(q,0,sizeof(*q));q->address=page;q->size=s->pages[i].size;memcpy(q->before,page_data,q->size);}SeShadowImportPage64*q=&imp->pages[k];uint64_t lo=address>page?address:page,hi=end<page+SE_SHADOW_PAGE64?end:page+SE_SHADOW_PAGE64;memset(q->written+(lo-page),1,(size_t)(hi-lo));}
  uint64_t next=page+SE_SHADOW_PAGE64;if(next<=page)break;page=next;
 }
 (void)host;
}
static inline int se_shadow_dispatch64(SeCpu*c,uint64_t target){
 SeShadowPlatform64*platform=se_shadow_platform64(c);
 SeShadow64*s=platform?(SeShadow64*)platform->observer_state:NULL;
 if(!s||!s->original_dispatch)return SE_TARGET;
 if(s->cpu!=c)return s->original_dispatch(c,target);
 if(s->active_import!=UINT_MAX)return s->original_dispatch(c,target);
 /* In this build imports/providers use the 0x7000... dispatch namespace;
  * original executable targets stay in the 0x140... PE image. */
 if(target<UINT64_C(0x7000000000))return s->original_dispatch(c,target);
 if(s->import_count==s->import_capacity){unsigned cap=s->import_capacity?s->import_capacity*2:16;if(cap>65536){s->failed=1;return SE_TARGET;}void*p=realloc(s->imports,(size_t)cap*sizeof(*s->imports));if(!p){s->failed=1;return SE_TARGET;}s->imports=p;s->import_capacity=cap;}
 unsigned index=s->import_count++;SeShadowImport64*e=&s->imports[index];memset(e,0,sizeof(*e));e->target=target;e->before=*c;unsigned saved=s->active_import;s->active_import=index;int rc=s->original_dispatch(c,target);s->active_import=saved;e=&s->imports[index];e->after=*c;
 for(unsigned i=0;i<e->page_count;++i){SeShadowImportPage64*q=&e->pages[i];for(size_t j=0;j<c->region_count;++j)if(q->address>=c->regions[j].base&&q->address-c->regions[j].base<c->regions[j].size){memcpy(q->after,c->regions[j].data+(q->address-c->regions[j].base),q->size);break;}}return rc;
}
static inline int se_shadow_call64(SeCpu*c,uint64_t target,SeBodyEntry64 entry){
 if(se_shadow_active64)return entry?se_body_guest_invoke64(c,entry):SE_TARGET;
 const char*want=getenv("SE64_SHADOW_PC"),*every_env=getenv("SE64_SHADOW_EVERY"),*path=getenv("SE64_SHADOW_FILE");
 if(!want||!path||!*path||!entry)return entry?se_body_guest_invoke64(c,entry):SE_TARGET;
 char*end=NULL;uint64_t pc=strtoull(want,&end,0);if(!end||*end||pc!=target)return se_body_guest_invoke64(c,entry);
 unsigned long every=every_env?strtoul(every_env,&end,10):1;if((every_env&&(!end||*end))||every<1)return se_body_guest_invoke64(c,entry);
 static __thread unsigned seen;if((++seen-1)%every)return se_body_guest_invoke64(c,entry);
 SeShadow64 s={.cpu=c,.regions=c->regions,.region_count=c->region_count,.original_dispatch=c->dispatch,.trace_stride=1,.active_import=UINT_MAX};
 const char*trace_env=getenv("SE64_SHADOW_TRACE_EVERY");if(trace_env&&*trace_env){char*trace_end=NULL;unsigned long v=strtoul(trace_env,&trace_end,10);if(trace_end&&!*trace_end&&v>0&&v<=UINT_MAX)s.trace_stride=(unsigned)v;}
 s.pages=calloc(SE_SHADOW_MAX_PAGES64,sizeof(*s.pages));
 if(!s.pages)return se_body_guest_invoke64(c,entry);
 SeCpu before=*c;SeShadowPlatform64 platform={.magic=SE_SHADOW_CONTEXT_MAGIC64,.original=c->platform_context,.observer=se_shadow_observe64,.trace=se_shadow_trace_observe64,.observer_state=&s,.owner=c};SeShadowPlatform64*old_platform=se_shadow_active64;void*old_context=c->platform_context;
 se_hw_suspend_weak64();se_shadow_active64=&platform;c->platform_context=&platform;se_mem_epoch_bump_cause64(SE_EPOCH_CAUSE_OBSERVER);if(c->dispatch)c->dispatch=se_shadow_dispatch64;
 int status=se_body_guest_invoke64(c,entry);
 c->dispatch=s.original_dispatch;c->platform_context=old_context;se_shadow_active64=old_platform;se_mem_epoch_bump_cause64(SE_EPOCH_CAUSE_OBSERVER);se_hw_resume_weak64();
 FILE*f=fopen(path,"ab");if(!f){free(s.pages);for(unsigned i=0;i<s.import_count;++i)free(s.imports[i].pages);free(s.imports);free(s.trace);return status;}
 SeShadowFileHeader64 h={.magic={'S','E','6','4','S','H','D','W'},.version=3,.page_size=SE_SHADOW_PAGE64,.page_count=s.count,.import_count=s.import_count,.trace_count=s.trace_count,.trace_stride=s.trace_stride,.trace_truncated=s.trace_truncated,.target=target,.cpu_before=before,.cpu_after=*c};
 int bad=s.failed||fwrite(&h,sizeof(h),1,f)!=1;
 for(unsigned i=0;!bad&&i<s.count;++i){SeShadowPage64*p=&s.pages[i];SeShadowPageHeader64 ph={p->address,p->size,p->write_seen};bad=fwrite(&ph,sizeof(ph),1,f)!=1||fwrite(p->before,1,p->size,f)!=p->size;
  uint8_t*post=NULL;for(size_t j=0;j<c->region_count;++j)if(p->address>=c->regions[j].base&&p->address-c->regions[j].base<c->regions[j].size){post=c->regions[j].data+(p->address-c->regions[j].base);break;}
  if(!post)bad=1;else if(!bad)bad=fwrite(post,1,p->size,f)!=p->size||fwrite(p->written,1,p->size,f)!=p->size;
 }
 for(unsigned i=0;!bad&&i<s.import_count;++i){SeShadowImport64*imp=&s.imports[i];SeShadowImportRecord64 rec={.target=imp->target,.before=imp->before,.after=imp->after,.page_count=imp->page_count};bad=fwrite(&rec,sizeof rec,1,f)!=1;for(unsigned j=0;!bad&&j<imp->page_count;++j){SeShadowImportPage64*q=&imp->pages[j];SeShadowPageHeader64 ph={q->address,q->size,1};bad=fwrite(&ph,sizeof ph,1,f)!=1||fwrite(q->before,1,q->size,f)!=q->size||fwrite(q->after,1,q->size,f)!=q->size||fwrite(q->written,1,q->size,f)!=q->size;}}
 for(unsigned i=0;!bad&&i<s.trace_count;++i){SeShadowTraceRecord64 rec={s.trace[i].pc,s.trace[i].state_hash};bad=fwrite(&rec,sizeof rec,1,f)!=1;}
 if(fclose(f))bad=1;free(s.pages);for(unsigned i=0;i<s.import_count;++i)free(s.imports[i].pages);free(s.imports);free(s.trace);
 if(bad)fprintf(stderr,"shadow64_capture_failed target=0x%llx pages=%u\n",(unsigned long long)target,s.count);
 else fprintf(stderr,"shadow64_capture64 target=0x%llx pages=%u calls=%u trace=%u/%u truncated=%d status=%d file=%s\n",(unsigned long long)target,s.count,s.import_count,s.trace_count,s.trace_stride,s.trace_truncated,status,path);
 return status;
}
#endif
