/* Opt-in test input. Observations never write guest CPU/memory. No SDL dependency. */
#ifndef SE64_SCRIPT_EVENTS64_H
#define SE64_SCRIPT_EVENTS64_H
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include "runtime.h"
#define SE_SCRIPT_CAP64 256
#define SE_SCRIPT_SHOW64 1
#define SE_SCRIPT_HIDE64 2
#define SE_SCRIPT_KEY64 1
#define SE_SCRIPT_XINPUT64 2
#define SE_SCRIPT_AXIS64 3
typedef struct { unsigned event,menu,occurrence,kind,code,down,armed,done; uint64_t delay,due; } SeScriptRule64;
typedef struct { SeScriptRule64 rules[SE_SCRIPT_CAP64]; unsigned count,seen[2][4],uses_xinput; uint64_t present; uint16_t buttons; int32_t axes[6]; uint32_t packet; } SeScriptEvents64;
typedef int(*SeScriptSink64)(void*,unsigned,unsigned,unsigned,uint64_t);
static inline const char*se_script_menu_name64(unsigned n){static const char*const names[]={"MainMenu","LoadingMenu","MessageBoxMenu","RaceSexMenu"};return n<4?names[n]:"unknown";}
static inline int se_script_number64(const char**p,uint64_t*out){
 const char*s=*p;uint64_t n=0;if(*s<'0'||*s>'9')return -1;
 while(*s>='0'&&*s<='9'){unsigned d=(unsigned)(*s++-'0');if(n>(UINT64_MAX-d)/10)return -1;n=n*10+d;}*p=s;*out=n;return 0;
}
static inline int se_script_literal64(const char**p,const char*word){size_t n=strlen(word);if(strncmp(*p,word,n))return 0;*p+=n;return 1;}
/* Parse transactionally: malformed/overflow/unknown actions leave the previous schedule intact.
 * Each rule fires ONCE at the selected occurrence (default #1). +0 means the first
 * successful Present after observation, +N means N additional successful Presents. */
static inline int se_script_parse64(SeScriptEvents64*out,const char*text){
 SeScriptEvents64 s;memset(&s,0,sizeof s);const char*p=text?text:"";
 while(*p){if(s.count==SE_SCRIPT_CAP64)return -1;SeScriptRule64*r=&s.rules[s.count];
  if(se_script_literal64(&p,"menu_show:"))r->event=SE_SCRIPT_SHOW64;
  else if(se_script_literal64(&p,"menu_hide:"))r->event=SE_SCRIPT_HIDE64;else return -1;
  unsigned m;for(m=0;m<4;++m){const char*q=p;if(se_script_literal64(&q,se_script_menu_name64(m))&&(*q=='#'||*q=='+')){p=q;break;}}if(m==4)return -1;r->menu=m;
  uint64_t n=1;if(*p=='#'){++p;if(se_script_number64(&p,&n)||!n||n>UINT32_MAX)return -1;}r->occurrence=(unsigned)n;
  if(*p++!='+'||se_script_number64(&p,&r->delay)||r->delay==UINT64_MAX||*p++!=':')return -1;
  static const struct{const char*name;unsigned kind,code;}keys[]={
   {"DIK_RETURN",1,40},{"DIK_ESCAPE",1,41},{"DIK_SPACE",1,44},{"DIK_TAB",1,43},
   {"DIK_UP",1,82},{"DIK_DOWN",1,81},{"DIK_LEFT",1,80},{"DIK_RIGHT",1,79},
   {"XINPUT_LX",3,0},{"XINPUT_LY",3,1},{"XINPUT_RX",3,2},{"XINPUT_RY",3,3},{"XINPUT_LT",3,4},{"XINPUT_RT",3,5},
   {"XINPUT_BACK",2,0x20},{"XINPUT_X",2,0x4000},{"XINPUT_Y",2,0x8000},
   {"XINPUT_LB",2,0x100},{"XINPUT_RB",2,0x200},{"XINPUT_L3",2,0x40},{"XINPUT_R3",2,0x80},
   {"XINPUT_A",2,0x1000},{"XINPUT_B",2,0x2000},{"XINPUT_START",2,0x10},
   {"XINPUT_UP",2,1},{"XINPUT_DOWN",2,2},{"XINPUT_LEFT",2,4},{"XINPUT_RIGHT",2,8}};
  unsigned k;for(k=0;k<sizeof keys/sizeof keys[0];++k){const char*q=p;if(se_script_literal64(&q,keys[k].name)&&*q==':'){p=q;r->kind=keys[k].kind;r->code=keys[k].code;break;}}
  if(k==sizeof keys/sizeof keys[0]){if(!se_script_literal64(&p,"SDL_")||se_script_number64(&p,&n)||n<1||n>=512)return -1;r->kind=SE_SCRIPT_KEY64;r->code=(unsigned)n;}
  if(*p++!=':')return -1;
  if(r->kind==SE_SCRIPT_AXIS64){unsigned negative=*p=='-';if(negative)++p;
   if(se_script_number64(&p,&n)||n>(r->code<4?(negative?32768u:32767u):255u)||(negative&&r->code>=4))return -1;
   r->down=(unsigned)(negative?-(int32_t)n:(int32_t)n);
  }else{if(*p!='0'&&*p!='1')return -1;r->down=(unsigned)(*p++-'0');}
  if(r->kind==SE_SCRIPT_XINPUT64||r->kind==SE_SCRIPT_AXIS64)s.uses_xinput=1;++s.count;
  if(!*p)break;if(*p++!=','||!*p)return -1;
 }*out=s;return 0;
}
static inline int se_script_observe64(SeScriptEvents64*s,unsigned event,unsigned menu){
 if(event<1||event>2||menu>=4)return -1;unsigned*n=&s->seen[event-1][menu];if(*n==UINT32_MAX)return -1;
 for(unsigned i=0;i<s->count;++i){SeScriptRule64*r=&s->rules[i];if(!r->armed&&r->event==event&&r->menu==menu&&r->occurrence==*n+1&&r->delay>=UINT64_MAX-s->present)return -1;}
 ++*n;for(unsigned i=0;i<s->count;++i){SeScriptRule64*r=&s->rules[i];if(!r->armed&&r->event==event&&r->menu==menu&&r->occurrence==*n){r->armed=1;r->due=s->present+1+r->delay;}}return 0;
}
/* Call for each successful Present. Stable script order for simultaneous actions. */
static inline int se_script_present64(SeScriptEvents64*s,SeScriptSink64 sink,void*context){
 if(!sink||s->present==UINT64_MAX)return -1;++s->present;
 for(unsigned i=0;i<s->count;++i){SeScriptRule64*r=&s->rules[i];if(r->armed&&!r->done&&r->due<=s->present){
  if(!sink(context,r->kind,r->code,r->down,s->present))return -1;
  if(r->kind==SE_SCRIPT_XINPUT64){uint16_t before=s->buttons;s->buttons=r->down?(uint16_t)(before|r->code):(uint16_t)(before&~r->code);if(before!=s->buttons)++s->packet;}
  if(r->kind==SE_SCRIPT_AXIS64){int32_t value=(int32_t)r->down;if(s->axes[r->code]!=value){s->axes[r->code]=value;++s->packet;}}
  r->done=1;
 }}return 0;
}
static inline void se_script_xinput_state64(const SeScriptEvents64*s,uint8_t out[16]){memset(out,0,16);for(unsigned i=0;i<4;++i)out[i]=(uint8_t)(s->packet>>(i*8));out[4]=(uint8_t)s->buttons;out[5]=(uint8_t)(s->buttons>>8);out[6]=(uint8_t)s->axes[4];out[7]=(uint8_t)s->axes[5];for(unsigned i=0;i<4;++i){uint16_t v=(uint16_t)s->axes[i];out[8+2*i]=(uint8_t)v;out[9+2*i]=(uint8_t)(v>>8);}}
/* Pinned GOG image's RTTI menu vtables, slot 4 = ProcessMessage. UIMessage is
 * {BSFixedString name @0, uint32_t type @8, data @16}. 1=show, 3=hide, 4=force-hide.
 * An event means ORIGINAL MESSAGE DELIVERY, not proof of pixels or accepted NEW.
 * Returning a snapshot before dispatch avoids a dangling message after return. */
/* Keep the diagnostic CPU snapshot off every ordinary dispatch frame at O2.
 * The route checks, observer handling and full snapshot semantics are unchanged. */
static __attribute__((noinline)) int se_script_guest_event64(const SeCpu*c,uint64_t target,unsigned*event,unsigned*menu){
 unsigned m;switch(target){case UINT64_C(0x1409454b0):m=0;break;case UINT64_C(0x140937060):m=1;break;case UINT64_C(0x14094da60):m=2;break;case UINT64_C(0x140952a10):m=3;break;default:return 0;}
 if(!c||c->error||c->r[2]>UINT64_MAX-8)return 0;SeCpu peek=*c;peek.platform_context=NULL;
 uint32_t t=(uint32_t)se_load(&peek,c->r[2]+8,4);if(peek.error)return 0;
 if(t!=1&&t!=3&&t!=4)return 0;*event=t==1?SE_SCRIPT_SHOW64:SE_SCRIPT_HIDE64;*menu=m;return 1;
}

/* Optional observations of pinned original input-handler entry/return. The
 * look event +28/+2c -> control data +8/+c copy is independently recovered
 * from the unchanged GOG image at 1407a1700. Names are static symbols until
 * an actual dispatch/return is observed. No callback or guest write occurs. */
typedef struct {
 uint64_t target,args[3],rsp,ret,serial;
 uint32_t device,type,id,x,y,look_x,look_y;
 unsigned valid;char action[49];
} SeScriptHandlerFrame64;
static inline unsigned se_script_handler_point64(uint64_t target){
 switch(target){case UINT64_C(0x1407a1700):return 1; /* LookHandler::ProcessThumbstick */
 case UINT64_C(0x14094bf90):return 2; /* MenuOpenHandler::ProcessButton */
 case UINT64_C(0x14094b740):return 3; /* ClickHandler::ProcessButton */
 case UINT64_C(0x14094b860):return 4; /* DirectionHandler::ProcessButton */
 case UINT64_C(0x1407a1090):return 5; /* ActivateHandler::ProcessButton */
 default:return 0;}
}
static inline uint64_t se_script_peek64(const SeCpu*c,uint64_t a,unsigned size,unsigned*valid){
 if(!c||!a||a>UINT64_MAX-size){*valid=0;return 0;}SeCpu peek=*c;peek.platform_context=NULL;
 uint64_t v=se_load(&peek,a,size);if(peek.error)*valid=0;return v;
}
/* These optional observers copy SeCpu for safe peeks. Keep those cold frames
 * out of the ordinary recursive dispatcher, including when diagnostics are off. */
static __attribute__((noinline)) void se_script_handler_capture64(const SeCpu*c,uint64_t target,SeScriptHandlerFrame64*f){
 memset(f,0,sizeof *f);f->target=target;f->args[0]=c->r[1];f->args[1]=c->r[2];f->args[2]=c->r[8];f->rsp=c->r[4];f->valid=1;
 f->ret=se_script_peek64(c,f->rsp,8,&f->valid);
 uint64_t event=f->args[1];if(event>UINT64_MAX-0x30){f->valid=0;return;}
 f->device=(uint32_t)se_script_peek64(c,event+8,4,&f->valid);f->type=(uint32_t)se_script_peek64(c,event+12,4,&f->valid);f->id=(uint32_t)se_script_peek64(c,event+32,4,&f->valid);
 f->x=(uint32_t)se_script_peek64(c,event+40,4,&f->valid);f->y=(uint32_t)se_script_peek64(c,event+44,4,&f->valid);
 unsigned string_valid=1;uint64_t name=se_script_peek64(c,event+24,8,&string_valid);
 for(unsigned i=0;i<48&&string_valid&&name&&name<=UINT64_MAX-i;++i){unsigned ch=(unsigned)se_script_peek64(c,name+i,1,&string_valid);if(!ch)break;f->action[i]=ch>=32&&ch<127?(char)ch:'?';}
 if(target==UINT64_C(0x1407a1700)){
  if(f->args[2]>UINT64_MAX-16){f->valid=0;return;}
  f->look_x=(uint32_t)se_script_peek64(c,f->args[2]+8,4,&f->valid);f->look_y=(uint32_t)se_script_peek64(c,f->args[2]+12,4,&f->valid);
 }
}
static __attribute__((noinline)) void se_script_handler_end64(const SeCpu*c,const SeScriptHandlerFrame64*f,int rc,uint64_t present){
 if(!f->serial)return;unsigned valid=f->valid;uint32_t x=0,y=0;
 if(f->target==UINT64_C(0x1407a1700)&&f->args[2]<=UINT64_MAX-16){x=(uint32_t)se_script_peek64(c,f->args[2]+8,4,&valid);y=(uint32_t)se_script_peek64(c,f->args[2]+12,4,&valid);}
 int saved_errno=errno;
 fprintf(stderr,"script_original_handler present=%llu target=0x%llx serial=%llu rc=%d cpu_error=%d ret=0x%llx rip=0x%llx rsp_before=0x%llx rsp_after=0x%llx this=0x%llx event=0x%llx data=0x%llx device=%u type=%u id=%u action=%s value_bits=%08x,%08x look_before=%08x,%08x look_after=%08x,%08x valid=%u observer_only=1\n",(unsigned long long)present,(unsigned long long)f->target,(unsigned long long)f->serial,rc,c->error,(unsigned long long)f->ret,(unsigned long long)c->rip,(unsigned long long)f->rsp,(unsigned long long)c->r[4],(unsigned long long)f->args[0],(unsigned long long)f->args[1],(unsigned long long)f->args[2],f->device,f->type,f->id,f->action,f->x,f->y,f->look_x,f->look_y,x,y,valid);
 errno=saved_errno;
}
#endif
