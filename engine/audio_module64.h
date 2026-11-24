/* Exact observed XAudio2_7.dll module ownership; not a generic DLL loader.
 * Caller holds the guest process execution turn across these operations.
 * Backend context construction does not initialize SDL audio/create an engine.
 * COM interface/Initialize/voices/exports remain separate observed contracts. */
#ifndef SE64_AUDIO_MODULE64_H
#define SE64_AUDIO_MODULE64_H
#include "crt.h"
#include "native_audio64.h"
#define SE_AUDIO_MODULE_HANDLE64 UINT64_C(0x7100000100)
#define SE_AUDIO_MODULE_BACKEND_BASE64 UINT64_C(0x7e50000000)
typedef struct{SeAudioBackend64*backend;uint32_t references;}SeAudioModule64;
static inline int se_audio_module_return_check64(SeCpu*c,uint64_t*resume){
 if(c->error)return c->error;
 if(c->r[4]>UINT64_MAX-8)return c->error=SE_MEMORY;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 *resume=se_load(c,c->r[4],8);return c->error;
}
static inline int se_audio_module_return64(SeCpu*c,uint64_t resume,uint64_t value){
 c->r[0]=value;c->rip=resume;c->r[4]+=8;return SE_OK;
}
static inline int se_audio_module_name64(SeCpu*c,uint64_t address){
 static const char expected[]="xaudio2_7.dll";char name[64];unsigned n;
 if(!address)return c->error=SE_TARGET;
 for(n=0;n<sizeof(name);++n){
  if(address>UINT64_MAX-n)return c->error=SE_MEMORY;
  unsigned ch=(unsigned)se_load(c,address+n,1);if(c->error)return c->error;
  if(ch>127)return c->error=SE_TARGET;
  name[n]=(char)(ch>='A'&&ch<='Z'?ch+('a'-'A'):ch);
  if(!ch)break;
 }
 if(n==sizeof(name)||n!=sizeof(expected)-1||memcmp(name,expected,sizeof(expected)))return c->error=SE_TARGET;
 return SE_OK;
}
static inline int se_audio_module_load_library_a64(SeCpu*c,SeAudioModule64*m){
 uint64_t resume,name=se_winarg(c,0);if(c->error)return c->error;
 if(!m)return c->error=SE_TARGET;
 if(se_audio_module_name64(c,name)||se_audio_module_return_check64(c,&resume))return c->error;
 if((m->references!=0)!=(m->backend!=NULL)||m->references==UINT32_MAX)return c->error=SE_TARGET;
 if(!m->references){SeAudioBackend64*p=se_audio_backend_new64(SE_AUDIO_MODULE_BACKEND_BASE64);if(!p)return c->error=SE_TARGET;m->backend=p;}
 ++m->references;return se_audio_module_return64(c,resume,SE_AUDIO_MODULE_HANDLE64);
}
static inline int se_audio_module_get_backend64(SeCpu*c,SeAudioModule64*m,uint64_t handle,SeAudioBackend64**out){
 if(c->error)return c->error;
 if(!m||!out||handle!=SE_AUDIO_MODULE_HANDLE64||!m->references||!m->backend)return c->error=SE_TARGET;
 *out=m->backend;return SE_OK;
}
static inline int se_audio_module_free_library64(SeCpu*c,SeAudioModule64*m){
 uint64_t resume,handle=se_winarg(c,0);if(c->error)return c->error;
 if(!m||handle!=SE_AUDIO_MODULE_HANDLE64||!m->references||!m->backend)return c->error=SE_TARGET;
 if(se_audio_module_return_check64(c,&resume))return c->error;
 if(m->references==1){if(se_audio_backend_delete64(m->backend)!=SE_AUDIO_OK)return c->error=SE_TARGET;m->backend=NULL;}
 --m->references;return se_audio_module_return64(c,resume,1);
}
#endif
