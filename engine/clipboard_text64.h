/* Process-local Win32 clipboard for real movable HGLOBAL text, shared by
 * guest threads under the process turn. No OS clipboard is consulted.
 * Same-format UTF-16/8-bit text is preserved; cross-format synthesis admits
 * ASCII only (the common subset of ANSI/OEM/Unicode). Delayed rendering,
 * external owners and other payload formats explicitly stop. */
#ifndef SE64_CLIPBOARD_TEXT64_H
#define SE64_CLIPBOARD_TEXT64_H
#include "global_moveable64.h"
enum{SE_CLIP64_GET,SE_CLIP64_AVAILABLE,SE_CLIP64_EMPTY,SE_CLIP64_SET,SE_CLIP64_OPEN,SE_CLIP64_CLOSE};
typedef struct{uint32_t format;uint64_t handle;}SeClipboardTextEntry64;
typedef struct{
 SeGlobalMemory64*memory;uint64_t open_thread,open_window,owner_window;
 SeClipboardTextEntry64 entry[4];unsigned count,locale_available;
 /* Notify the previous owner with WM_DESTROYCLIPBOARD before EmptyClipboard.
  * A missing callback is an explicit stop if a previous owner has data.
  * The embedding callback must preserve caller CPU state like a WndProc call. */
 int(*destroy_notify)(SeCpu*,void*,uint64_t);void*notify_context;
}SeClipboardText64;
static inline void se_clipboard_text_setup64(SeClipboardText64*s,SeGlobalMemory64*m){memset(s,0,sizeof*s);s->memory=m;}
static inline int se_clipboard_text_result64(SeCpu*c,uint64_t value,uint32_t error){
 if(error)se_win_error(c,error);return c->error?c->error:se_crt_return(c,value);
}
static inline int se_clipboard_text_index64(const SeClipboardText64*s,uint32_t format){
 for(unsigned i=0;i<s->count;++i)if(s->entry[i].format==format)return(int)i;return -1;
}
static inline int se_clipboard_text_format64(uint32_t f){return f==1||f==7||f==13;}
/* Bound all scans by the actual allocation, not by a fabricated string size. */
static inline int se_clipboard_text_length64(SeCpu*c,const SeGlobalBlock64*b,uint32_t format,size_t*length,int ascii){
 if(!b||!b->pointer||b->bytes>UINT64_C(0x100000))return c->error=SE_TARGET;
 unsigned width=format==13?2:1;size_t chars=(size_t)b->bytes/width;
 for(size_t i=0;i<chars;++i){uint32_t ch=(uint32_t)se_load(c,b->pointer+i*width,width);if(c->error)return c->error;
  if(!ch){*length=i;return 0;}if(ascii&&ch>127)return c->error=SE_TARGET;
 }
 return c->error=SE_TARGET;
}
static inline int se_clipboard_text_import64(SeCpu*c,SeClipboardText64*s,unsigned api,uint64_t thread,uint64_t live_window){
 if(c->error)return c->error;
 if(!s||!s->memory||!thread||api>SE_CLIP64_CLOSE)return c->error=SE_TARGET;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 uint32_t format=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 if(api==SE_CLIP64_OPEN){
  uint64_t window=se_winarg(c,0);if(window&&(!live_window||window!=live_window))return c->error=SE_TARGET;
  if(s->open_thread)return se_clipboard_text_result64(c,0,5);
  s->open_thread=thread;s->open_window=window;return se_crt_return(c,1); /* owner changes only at Empty */
 }
 if(api==SE_CLIP64_AVAILABLE){
  int available=se_clipboard_text_index64(s,format)>=0;
  if(se_clipboard_text_format64(format))for(unsigned i=0;i<s->count;++i)available|=se_clipboard_text_format64(s->entry[i].format);
  if(format==16)available|=s->locale_available;return se_crt_return(c,!!available);
 }
 if(s->open_thread!=thread)return se_clipboard_text_result64(c,0,1418);
 if(api==SE_CLIP64_CLOSE){
  for(unsigned i=0;i<s->count;++i){SeGlobalBlock64*b=se_gmem_find64(s->memory,s->entry[i].handle);if(!b||b->locks)return c->error=SE_TARGET;}
  if(se_clipboard_text_index64(s,1)>=0)s->locale_available=1;
  s->open_thread=0;s->open_window=0;return se_crt_return(c,1);
 }
 if(api==SE_CLIP64_EMPTY){
  for(unsigned i=0;i<s->count;++i){SeGlobalBlock64*b=se_gmem_find64(s->memory,s->entry[i].handle);
   if(!b||!b->clipboard_owned||b->locks||!se_winheap_live(s->memory->heap,b->pointer))return c->error=SE_TARGET;
  }
  if(s->owner_window){
   if(!s->destroy_notify)return c->error=SE_TARGET;
   if(s->destroy_notify(c,s->notify_context,s->owner_window))return c->error?c->error:(c->error=SE_TARGET);
  }
  for(unsigned i=0;i<s->count;++i)if(se_gmem_release64(c,s->memory,se_gmem_find64(s->memory,s->entry[i].handle)))return c->error;
  s->count=0;s->locale_available=0;s->owner_window=s->open_window;return se_crt_return(c,1);
 }
 if(api==SE_CLIP64_SET){
  uint64_t handle=se_winarg(c,1);if(c->error)return c->error;
  if(!se_clipboard_text_format64(format)||!s->owner_window||s->owner_window!=s->open_window||!handle)return c->error=SE_TARGET;
  SeGlobalBlock64*b=se_gmem_find64(s->memory,handle);size_t length=0;
  if(!b)return c->error=SE_TARGET; /* Set requires GMEM_MOVEABLE, not a fixed pointer */
  if(se_clipboard_text_length64(c,b,format,&length,0))return c->error;
  int index=se_clipboard_text_index64(s,format);
  if(index>=0&&s->entry[index].handle==handle)return se_crt_return(c,handle);
  /* Replacement after synthesized data, multiple explicit formats or a
   * cross-owner transfer needs a wider lifetime policy and explicitly stops. */
  if(b->clipboard_owned||s->count>1||(s->count&&index<0))return c->error=SE_TARGET;
  if(index>=0){SeGlobalBlock64*old=se_gmem_find64(s->memory,s->entry[index].handle);
   if(!old||old->locks)return c->error=SE_TARGET;if(se_gmem_release64(c,s->memory,old))return c->error;
  }else index=(int)s->count++;
  s->entry[index]=(SeClipboardTextEntry64){format,handle};b->clipboard_owned=1;return se_crt_return(c,handle);
 }
 if(api!=SE_CLIP64_GET)return c->error=SE_TARGET;
 int index=se_clipboard_text_index64(s,format);
 if(index>=0){SeGlobalBlock64*b=se_gmem_find64(s->memory,s->entry[index].handle);
  if(!b||!b->clipboard_owned||!se_winheap_live(s->memory->heap,b->pointer))return c->error=SE_MEMORY;
  return se_crt_return(c,b->handle);
 }
 if(format==16&&!s->locale_available)return se_clipboard_text_result64(c,0,0);
 if(!se_clipboard_text_format64(format)&&format!=16)return s->count?(c->error=SE_TARGET):se_crt_return(c,0);
 if(!s->count)return se_crt_return(c,0); /* absent data, no invented format */
 if(s->count==4)return c->error=SE_TARGET;
 SeGlobalBlock64*source=NULL;uint32_t source_format=0;size_t length=0;
 if(format!=16){for(unsigned i=0;i<s->count;++i)if(se_clipboard_text_format64(s->entry[i].format)){source=se_gmem_find64(s->memory,s->entry[i].handle);source_format=s->entry[i].format;break;}
  if(!source)return c->error=SE_TARGET;if(se_clipboard_text_length64(c,source,source_format,&length,1))return c->error;
 }
 uint64_t handle=0,bytes=format==16?4:(length+1)*(format==13?2u:1u);
 if(se_gmem_allocate64(c,s->memory,bytes,&handle))return c->error;if(!handle)return se_crt_return(c,0);
 SeGlobalBlock64*dest=se_gmem_find64(s->memory,handle);
 if(format==16)se_store(c,dest->pointer,0x409,4); /* declared en-US input-language profile */
 else for(size_t i=0;i<=length;++i){uint64_t ch=se_load(c,source->pointer+i*(source_format==13?2:1),source_format==13?2:1);se_store(c,dest->pointer+i*(format==13?2:1),ch,format==13?2:1);}
 if(c->error)return c->error;
 dest->clipboard_owned=1;s->entry[s->count++]=(SeClipboardTextEntry64){format,handle};return se_crt_return(c,handle);
}
#endif
