/* Local in-process COM apartment registration, independently implemented.
 * STA identity/thread ownership and the common process MTA are real state.
 * No class activation, RPC, OLE/DDE, proxy marshalling or message dispatch is
 * provided; those services remain explicit untranslated imports. Only modes
 * STA/MTA are admitted. This is not the Windows ole32 implementation.
 */
#ifndef SE64_COM64_H
#define SE64_COM64_H
#include "win64.h"
#define SE_COM_MTA UINT64_C(0x7700000000)
#define SE_COM_STA UINT64_C(0x7700000100)
enum{SE_COM_INITIALIZE,SE_COM_INITIALIZE_EX,SE_COM_UNINITIALIZE};
typedef struct{pthread_mutex_t gate;uint64_t next_sta,first_sta_thread;uint32_t sta_users,mta_users;}SeComProcess;
typedef struct{SeComProcess*process;pthread_t owner;uint64_t thread,apartment;uint32_t references,mode;}SeComThread;
static inline int se_com_setup(SeComProcess*p){memset(p,0,sizeof(*p));p->next_sta=1;return pthread_mutex_init(&p->gate,NULL);}
static inline int se_com_destroy(SeComProcess*p){pthread_mutex_lock(&p->gate);int busy=p->sta_users||p->mta_users;pthread_mutex_unlock(&p->gate);return busy?EBUSY:pthread_mutex_destroy(&p->gate);}
/* Fresh caller-owned thread state only; never move a live apartment to another
 * native/guest thread. Guest thread IDs are from the process's common provider. */
static inline int se_com_attach(SeComProcess*p,SeComThread*t,uint64_t id){if(!id)return EINVAL;memset(t,0,sizeof(*t));t->process=p;t->owner=pthread_self();t->thread=id;return 0;}
static inline int se_com_import(SeCpu*c,SeComThread*t,unsigned api){
 if(c->error)return c->error;
 if(!t||!t->process||!pthread_equal(t->owner,pthread_self()))return c->error=SE_TARGET;
 /* Reject a bad RET before changing apartment state or assigning HRESULT. */
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 uint64_t reserved=api==SE_COM_UNINITIALIZE?0:se_winarg(c,0);uint32_t flags=api==SE_COM_INITIALIZE_EX?(uint32_t)se_winarg(c,1):2;if(c->error)return c->error;
 if(api>SE_COM_UNINITIALIZE||flags&~2u)return c->error=SE_TARGET;
 if(reserved)return se_crt_return(c,UINT32_C(0x80070057)); /* E_INVALIDARG */
 SeComProcess*p=t->process;uint32_t result=0;pthread_mutex_lock(&p->gate);
 if(api==SE_COM_UNINITIALIZE){
  if(!t->references)c->error=SE_TARGET;
  else if(t->references==1&&t->mode==2&&p->first_sta_thread==t->thread&&(p->sta_users>1||p->mta_users))c->error=SE_TARGET; /* first STA must be last */
  else if(--t->references==0){if(t->mode==2){--p->sta_users;if(p->first_sta_thread==t->thread)p->first_sta_thread=0;}else --p->mta_users;t->apartment=0;t->mode=0;}
 }else if(t->references){
  if(t->mode!=flags)result=UINT32_C(0x80010106); /* RPC_E_CHANGED_MODE, no mutation */
  else if(t->references==UINT32_MAX)c->error=SE_TARGET;
  else{++t->references;result=1;} /* S_FALSE still requires balancing */
 }else{
  if(flags==2){
   if(p->next_sta>(UINT64_MAX-SE_COM_STA)/16)c->error=SE_TARGET;
   else{t->apartment=SE_COM_STA+16*(p->next_sta++-1);if(!p->sta_users)p->first_sta_thread=t->thread;++p->sta_users;}
  }else{t->apartment=SE_COM_MTA;++p->mta_users;}
  if(!c->error){t->references=1;t->mode=flags;}
 }
 pthread_mutex_unlock(&p->gate);if(c->error)return c->error;return se_crt_return(c,result);
}
static inline void se_com_snapshot(SeComProcess*p,SeComThread*t,uint64_t*out){
 pthread_mutex_lock(&p->gate);out[0]=p->next_sta;out[1]=p->first_sta_thread;out[2]=p->sta_users;out[3]=p->mta_users;out[4]=t->thread;out[5]=t->apartment;out[6]=t->references;out[7]=t->mode;pthread_mutex_unlock(&p->gate);
}
#endif
