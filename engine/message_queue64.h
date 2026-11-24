/* Main-thread message queue profile for the single native-bound window:
 * the image imports no PostMessage/PostThreadMessage/SendMessage/SetTimer and
 * no UpdateWindow/BeginPaint/ValidateRect/InvalidateRect, so with no delivered
 * input the queue holds only the synthesized WM_PAINT of a window made visible,
 * until DefWindowProcA(WM_PAINT) validates it (BeginPaint/EndPaint). PM_REMOVE
 * does not remove WM_PAINT. Already-queued native quit/input events, QS_* wake
 * masks, other window filters, inverted ranges and key messages in
 * TranslateMessage stop: no input translation claim. Declared gap: Windows
 * erases synchronously during ShowWindow (WM_NCPAINT/WM_ERASEBKGND); the
 * existing ShowWindow profile does not deliver those, and validation sends no
 * WM_ERASEBKGND. MSG time is the GetTickCount profile, pt the native cursor. */
#ifndef SE64_MESSAGE_QUEUE64_H
#define SE64_MESSAGE_QUEUE64_H
#include "crt.h"
typedef struct{uint64_t hwnd;int paint_pending;int(*pending_input)(int*);int(*cursor)(int*,int*);int(*tick)(void*,uint64_t*);void*tick_context;}SeMessageQueue64;
static inline int se_peek_message_main_import(SeCpu*c,SeMessageQueue64*q){
 uint64_t msg=c->r[1],filter=c->r[2];uint32_t min=(uint32_t)c->r[8],max=(uint32_t)c->r[9],flags=(uint32_t)se_winarg(c,4);if(c->error)return c->error;
 if(!q||!q->hwnd||!msg||(flags&~UINT32_C(3))||(filter&&filter!=q->hwnd&&filter!=UINT64_MAX)||((min||max)&&min>max))return c->error=SE_TARGET;
 int pending=0;if(!q->pending_input||!q->pending_input(&pending)||pending)return c->error=SE_TARGET;
 int range=!(min||max)||(min<=0x0f&&0x0f<=max);
 if(!q->paint_pending||filter==UINT64_MAX||!range)return se_crt_return(c,0);
 uint64_t time=0;int x=0,y=0;if(!q->tick||!q->tick(q->tick_context,&time)||!q->cursor||!q->cursor(&x,&y))return c->error=SE_TARGET;
 if(!se_ptr(c,msg,48,1))return c->error;
 se_store(c,msg,q->hwnd,8);se_store(c,msg+8,0x0f,4);se_store(c,msg+12,0,4);se_store(c,msg+16,0,8);se_store(c,msg+24,0,8);
 se_store(c,msg+32,(uint32_t)time,4);se_store(c,msg+36,(uint32_t)x,4);se_store(c,msg+40,(uint32_t)y,4);se_store(c,msg+44,0,4);if(c->error)return c->error;
 return se_crt_return(c,1);
}
static inline int se_translate_message_main_import(SeCpu*c){
 uint64_t msg=c->r[1];if(!msg)return c->error=SE_TARGET;uint32_t message=(uint32_t)se_load(c,msg+8,4);if(c->error)return c->error;
 if(message>=0x100&&message<=0x109)return c->error=SE_TARGET;
 return se_crt_return(c,0);
}
#endif
