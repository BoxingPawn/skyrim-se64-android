/* Process-local clipboard with real data. Open/Close keep the open/owner pair
 * (OpenClipboard records the new owner, already-open fails with
 * ERROR_ACCESS_DENIED, everything else fails with ERROR_CLIPBOARD_NOT_OPEN).
 * Data lives in GlobalAlloc-style guest heap blocks (the declared SeHeap
 * GMEM_FIXED addresses): SetClipboardData transfers ownership to the
 * clipboard, a second Set of the same format releases the replaced block, and
 * EmptyClipboard releases every block and assigns ownership to the window that
 * has the clipboard open (docs). GetClipboardData returns the clipboard's own
 * handle: the single window of this profile is the owner, so Windows would
 * hand back the same handle, and the caller must not free it. Only the text
 * formats CF_TEXT/CF_OEMTEXT/CF_UNICODETEXT are declared; a block must be
 * NUL-terminated inside its requested size (wide terminator, even size, for
 * CF_UNICODETEXT), which is the only bound this model needs because the block
 * is never copied or read here. round21:se64-glm-revfix: SetClipboardData
 * with the handle that format already holds is a no-op success (the clipboard
 * keeps its own block; nothing is freed or re-owned). The EmptyClipboard-before-
 * Set requirement of a non-NULL window owner is not modelled: this profile
 * opens with a NULL owner, which Windows allows to set data.
 * Automatic CF_TEXT/CF_OEMTEXT/CF_UNICODETEXT
 * synthesis (Windows converts between them) is NOT modeled: a format answers
 * only if it was set. Delayed rendering (hMem NULL) records the format as
 * available, but no WM_RENDERFORMAT is ever delivered in this profile, so its
 * data stays empty (GetClipboardData NULL+ERROR_INVALID_HANDLE). Guest GlobalFree
 * of a clipboard-owned block is not intercepted by the shared heap layer; the
 * next clipboard operation on it stops with SE_MEMORY instead. round21:se64-glm-user32b */
#ifndef SE64_CLIPBOARD64_H
#define SE64_CLIPBOARD64_H
#include "winheap64.h"
#include "window_state64.h"
#define SE_CLIP_ERROR_NOT_OPEN 1418u
#define SE_CLIP_ERROR_ACCESS_DENIED 5u
#define SE_CLIP_ERROR_INVALID_HANDLE 6u
enum{SE_CLIPBOARD_MAX64=8,SE_CLIP_CF_TEXT64=1,SE_CLIP_CF_OEMTEXT64=7,SE_CLIP_CF_UNICODETEXT64=13};
typedef struct{uint32_t format;uint64_t handle;uint64_t bytes;}SeClipboardEntry64;
typedef struct{int open;uint64_t owner;SeHeap*heap;SeClipboardEntry64 entry[SE_CLIPBOARD_MAX64];unsigned count;uint64_t released;}SeClipboard64;
static inline void se_clipboard_setup(SeClipboard64*board,SeHeap*heap){memset(board,0,sizeof*board);board->heap=heap;}
static inline int se_clipboard_result(SeCpu*c,uint64_t value,uint32_t error){
 if(error)se_win_error(c,error);return c->error?c->error:se_crt_return(c,value);
}
static inline int se_clipboard_index(const SeClipboard64*board,uint32_t format){
 for(unsigned i=0;i<board->count;++i)if(board->entry[i].format==format)return (int)i;
 return -1;
}
static inline int se_clipboard_text_format(uint32_t format){
 return format==SE_CLIP_CF_TEXT64||format==SE_CLIP_CF_OEMTEXT64||format==SE_CLIP_CF_UNICODETEXT64;
}
/* 1 when the block carries its terminator inside `bytes`, 0 when it does not,
 * -1 when the guest pointer itself is bad (SE_MEMORY already set). */
static inline int se_clipboard_terminated(SeCpu*c,uint64_t handle,uint64_t bytes,uint32_t format){
 if(!bytes)return 0;
 if(format==SE_CLIP_CF_UNICODETEXT64){
  if(bytes<2||(bytes&1))return 0;
  for(uint64_t i=0;i+2<=bytes;i+=2){uint16_t unit=(uint16_t)se_load(c,handle+i,2);if(c->error)return -1;if(!unit)return 1;}
  return 0;
 }
 for(uint64_t i=0;i<bytes;++i){uint8_t byte=(uint8_t)se_load(c,handle+i,1);if(c->error)return -1;if(!byte)return 1;}
 return 0;
}
static inline int se_open_clipboard_import(SeCpu*c,SeClipboard64*board,const SeWindowState64*window){
 uint64_t owner=se_winarg(c,0);if(c->error)return c->error;
 if(!board||!window||!window->handle||!window->alive||(owner&&owner!=window->handle))return c->error=SE_TARGET;
 if(board->open)return se_clipboard_result(c,0,SE_CLIP_ERROR_ACCESS_DENIED);
 board->open=1;board->owner=owner;return se_crt_return(c,1);
}
static inline int se_close_clipboard_import(SeCpu*c,SeClipboard64*board){
 if(c->error)return c->error;
 if(!board)return c->error=SE_TARGET;
 if(!board->open)return se_clipboard_result(c,0,SE_CLIP_ERROR_NOT_OPEN);
 board->open=0;return se_crt_return(c,1); /* data survives CloseClipboard */
}
/* Docs: empties the clipboard, frees the data it owns and assigns ownership to
 * the window that has the clipboard open (the owner recorded at Open time). */
static inline int se_empty_clipboard_import(SeCpu*c,SeClipboard64*board){
 if(c->error)return c->error;
 if(!board)return c->error=SE_TARGET;
 if(!board->open)return se_clipboard_result(c,0,SE_CLIP_ERROR_NOT_OPEN);
 for(unsigned i=0;i<board->count;++i){
  uint64_t handle=board->entry[i].handle;
  if(handle){ /* a freed clipboard-owned block is corrupt state, never silent success */
   if(!board->heap||!se_winheap_live(board->heap,handle))return c->error=SE_MEMORY;
   if(se_heap_free(c,board->heap,handle))return c->error;
   ++board->released;
  }
 }
 board->count=0;return se_crt_return(c,1);
}
static inline int se_is_clipboard_format_available_import(SeCpu*c,const SeClipboard64*board){
 uint32_t format=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 if(!board||!format)return c->error=SE_TARGET;
 return se_crt_return(c,se_clipboard_index(board,format)>=0); /* FALSE for anything not set, LastError untouched */
}
static inline int se_get_clipboard_data_import(SeCpu*c,SeClipboard64*board){
 uint32_t format=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 if(!board||!format||!se_clipboard_text_format(format))return c->error=SE_TARGET;
 if(!board->open)return se_clipboard_result(c,0,SE_CLIP_ERROR_NOT_OPEN);
 int at=se_clipboard_index(board,format);
 if(at<0)return se_clipboard_result(c,0,SE_CLIP_ERROR_INVALID_HANDLE); /* unset format */
 if(!board->entry[at].handle)return se_clipboard_result(c,0,SE_CLIP_ERROR_INVALID_HANDLE); /* never rendered */
 if(!board->heap||!se_winheap_live(board->heap,board->entry[at].handle))return c->error=SE_MEMORY;
 return se_crt_return(c,board->entry[at].handle); /* clipboard keeps ownership */
}
static inline int se_set_clipboard_data_import(SeCpu*c,SeClipboard64*board){
 uint32_t format=(uint32_t)se_winarg(c,0);uint64_t memory=se_winarg(c,1);if(c->error)return c->error;
 if(!board||!format||!se_clipboard_text_format(format))return c->error=SE_TARGET; /* CF_BITMAP & friends stop */
 if(!board->open)return se_clipboard_result(c,0,SE_CLIP_ERROR_NOT_OPEN);
 int at=se_clipboard_index(board,format);uint64_t bytes=0;
 if(memory){ /* must be one of our GlobalAlloc-style blocks, terminator inside the request */
  if(!board->heap||!se_winheap_live(board->heap,memory))return c->error=SE_MEMORY;
  if(!se_winheap_request64(board->heap,memory,&bytes))return c->error=SE_TARGET;
  int terminated=se_clipboard_terminated(c,memory,bytes,format);if(terminated<0)return c->error;
  if(!terminated)return c->error=SE_TARGET;
 }
 if(at<0){
  if(board->count==SE_CLIPBOARD_MAX64)return c->error=SE_TARGET; /* bounded format table */
  at=(int)board->count++;board->entry[at].format=format;
 }else if(board->entry[at].handle==memory&&memory){
  /* round21:se64-glm-revfix the handle the clipboard already owns: it stays in
   * place (freeing it would leave the entry dangling on a freed block). */
  return se_crt_return(c,memory);
 }else if(board->entry[at].handle){ /* the clipboard releases the replaced data */
  uint64_t old=board->entry[at].handle;
  if(!board->heap||!se_winheap_live(board->heap,old))return c->error=SE_MEMORY;
  if(se_heap_free(c,board->heap,old))return c->error;
  ++board->released;
 }
 board->entry[at].handle=memory;board->entry[at].bytes=bytes;
 return se_crt_return(c,memory); /* success: the handle the clipboard now owns (NULL when delayed) */
}
#endif
