/* Platform-independent contract tests for the real CRT state/callback bridge. */
#include <stdio.h>
#include <stdlib.h>
#include "crt.h"
#define BASE UINT64_C(0x500000000)
#define STACK UINT64_C(0x300000000)
#define TABLE (BASE+0x30100)
#define STOP UINT64_C(0x7000000000)
static unsigned visits[CRT_EXIT_MAX],count;
static unsigned invalid_calls;
static int invalid_return(SeCpu *c){(void)c;++invalid_calls;return 1;}
static int callback(SeCpu *c,uint64_t target){
    c->rip=target;
    if(target<0x100||target>0x102)return c->error=SE_TARGET;
    if((c->r[4]&15)!=8)abort();
    for(unsigned i=0;i<4;++i)se_store(c,c->r[4]+8+i*8,0xabcdef00+i,8);
    visits[count++]=(unsigned)target;return se_crt_return(c,target==0x101?7:0);
}
#define require(b) do {if(!(b)){fprintf(stderr,"failed line %u: %s\n",__LINE__,#b);abort();}}while(0)
static void enter(SeCpu *c,uint64_t a,uint64_t b){c->error=0;c->steps=0;c->r[4]=STACK+0x808;se_store(c,c->r[4],STOP,8);c->r[1]=a;c->r[2]=b;count=0;}
int main(void){
    uint8_t memory[262144],stack[4096];SeRegion regions[]={{BASE,sizeof(memory),memory,1},{STACK,sizeof(stack),stack,1}};
    SeCpu c={0};c.regions=regions;c.region_count=2;c.dispatch=callback;c.call_limit=32;c.step_limit=100000;c.flags=2;c.defined_flags=ARITH;
    SeCrt crt;const char *argv[]={"SkyrimSE.exe","--oracle","arg with spaces",NULL},*env[]={"SE64_TEST=1","LANG=C",NULL};
    require(!se_crt_setup(&c,&crt,BASE,sizeof(memory),argv,env));
    enter(&c,2,0);require(!se_crt_import(&c,&crt,SE_CRT_APP)&&se_load(&c,BASE+CRT_APP,4)==2);
    enter(&c,0x8000,0);require(!se_crt_import(&c,&crt,SE_CRT_FMODE)&&se_load(&c,BASE+CRT_FMODE,4)==0x8000);
    enter(&c,3,0);require(se_crt_import(&c,&crt,SE_CRT_FMODE)==SE_TRAP);
    crt.invalid_parameter=invalid_return;
    enter(&c,3,0);require(!se_crt_import(&c,&crt,SE_CRT_FMODE)&&c.r[0]==22&&se_load(&c,BASE+CRT_ERRNO,4)==22&&se_load(&c,BASE+CRT_FMODE,4)==0x8000&&invalid_calls==1);
    enter(&c,0,0);require(!se_crt_import(&c,&crt,SE_CRT_PCOMMODE)&&c.r[0]==BASE+CRT_COMMODE);se_store(&c,c.r[0],1,4);require(se_load(&c,BASE+CRT_COMMODE,4)==1);
    enter(&c,UINT64_C(0xffff000000000001),0);require(!se_crt_import(&c,&crt,SE_CRT_ARGV)&&se_load(&c,BASE+CRT_ARGC,4)==3);
    uint64_t av=se_load(&c,BASE+CRT_ARGV,8);require(!(av&7)&&se_load(&c,av+24,8)==0);
    uint64_t str=se_load(&c,av+16,8);require(!strcmp((char *)se_ptr(&c,str,16,0),"arg with spaces"));
    enter(&c,0,0);require(!se_crt_import(&c,&crt,SE_CRT_ENV));uint64_t ev=se_load(&c,BASE+CRT_ENV,8);require(!(ev&7)&&!se_load(&c,ev+16,8));
    enter(&c,1,0);require(!se_crt_import(&c,&crt,SE_CRT_LOCALE)&&c.r[0]==2&&se_load(&c,BASE+CRT_LOCALE,4)==1);
    enter(&c,0,0);require(!se_crt_import(&c,&crt,SE_CRT_LOCALE)&&c.r[0]==1);
    enter(&c,TABLE+256,0);require(!se_crt_import(&c,&crt,SE_CRT_SLIST)&&!se_load(&c,TABLE+256,8)&&se_load(&c,TABLE+264,8)==1);
    enter(&c,TABLE+257,0);require(se_crt_import(&c,&crt,SE_CRT_SLIST)==SE_ALIGNMENT);
    se_store(&c,TABLE,0,8);se_store(&c,TABLE+8,0x100,8);se_store(&c,TABLE+16,0x101,8);se_store(&c,TABLE+24,0x102,8);
    enter(&c,TABLE,TABLE+32);require(!se_crt_import(&c,&crt,SE_CRT_INITTERM_E)&&c.r[0]==7&&count==2&&visits[0]==0x100&&visits[1]==0x101&&c.rip==STOP&&c.r[4]==STACK+0x810);
    enter(&c,TABLE,TABLE+32);require(!se_crt_import(&c,&crt,SE_CRT_INITTERM)&&count==3&&visits[2]==0x102&&c.rip==STOP);
    enter(&c,TABLE,TABLE);require(!se_crt_import(&c,&crt,SE_CRT_INITTERM_E)&&!c.r[0]&&!count);
    enter(&c,TABLE+1,TABLE+16);require(se_crt_import(&c,&crt,SE_CRT_INITTERM_E)==SE_MEMORY);
    se_store(&c,TABLE+8,0x999,8);enter(&c,TABLE,TABLE+16);require(se_crt_import(&c,&crt,SE_CRT_INITTERM_E)==SE_TARGET&&c.rip!=STOP);
    se_store(&c,TABLE+8,0x100,8);
    for(unsigned i=0;i<3;++i){enter(&c,0x100+i,0);require(!se_crt_import(&c,&crt,SE_CRT_ATEXIT));}
    enter(&c,0,0);require(!se_crt_exit_callbacks(&c,&crt)&&count==3&&visits[0]==0x102&&visits[1]==0x101&&visits[2]==0x100&&!se_load(&c,BASE+CRT_EXITS,8));
    for(unsigned i=0;i<CRT_EXIT_MAX;++i){enter(&c,0x100+(i%3),0);require(!se_crt_import(&c,&crt,SE_CRT_ATEXIT)&&!c.r[0]);}
    enter(&c,0x100,0);require(!se_crt_import(&c,&crt,SE_CRT_ATEXIT)&&c.r[0]==UINT32_MAX&&se_load(&c,BASE+CRT_ERRNO,4)==12);
    /* Fill every slot, preserve startup vectors, then execute the full LIFO.
       This detects exit-table growth overwriting argv/env input slots. */
    require(se_load(&c,BASE+CRT_ARGV_INPUT,8)==av&&se_load(&c,BASE+CRT_ENV_INPUT,8)==ev);
    require(!strcmp((char *)se_ptr(&c,se_load(&c,av+16,8),16,0),"arg with spaces"));
    enter(&c,0,0);require(!se_crt_exit_callbacks(&c,&crt)&&count==CRT_EXIT_MAX);
    for(unsigned i=0;i<CRT_EXIT_MAX;++i)require(visits[i]==0x100+(CRT_EXIT_MAX-1-i)%3);
    require(!se_load(&c,BASE+CRT_EXITS,8));
    enter(&c,0,0);require(!se_crt_import(&c,&crt,SE_CRT_ONEXIT_INIT)&&c.r[0]==UINT32_MAX);
    memset(memory+(TABLE-BASE),0,24);
    enter(&c,TABLE,0);require(!se_crt_import(&c,&crt,SE_CRT_ONEXIT_INIT)&&!c.r[0]);
    for(unsigned i=0;i<32;++i){enter(&c,TABLE,0x100+(i%3));require(!se_crt_import(&c,&crt,SE_CRT_ONEXIT_REGISTER)&&!c.r[0]);}
    uint64_t first=se_load(&c,TABLE,8),last=se_load(&c,TABLE+8,8);
    require(first>UINT32_MAX&&last-first==256&&last==se_load(&c,TABLE+16,8));
    require(se_load(&c,first,8)==0x100&&se_load(&c,last-8,8)==0x101);
    enter(&c,TABLE,0);require(!se_crt_import(&c,&crt,SE_CRT_ONEXIT_INIT)&&se_load(&c,TABLE,8)==first);
    enter(&c,TABLE,0x102);require(!se_crt_import(&c,&crt,SE_CRT_ONEXIT_REGISTER)&&c.r[0]==UINT32_MAX);
    enter(&c,1,0);require(!se_crt_import(&c,&crt,SE_CRT_NEW_MODE)&&!c.r[0]);
    enter(&c,0,0);require(!se_crt_import(&c,&crt,SE_CRT_NEW_MODE)&&c.r[0]==1);
    enter(&c,2,0);require(!se_crt_import(&c,&crt,SE_CRT_NEW_MODE)&&c.r[0]==UINT32_MAX&&se_load(&c,BASE+CRT_NEW_MODE,4)==0);
    enter(&c,TABLE+512,0x1ff);c.r[8]=37;require(!se_crt_import(&c,&crt,SE_CRT_MEMSET)&&c.r[0]==TABLE+512);
    for(unsigned i=0;i<37;++i)require(memory[(TABLE-BASE)+512+i]==0xff);
    enter(&c,0,0);c.r[8]=0;require(!se_crt_import(&c,&crt,SE_CRT_MEMSET)&&!c.r[0]);
    enter(&c,BASE+sizeof(memory)-1,0);c.r[8]=2;require(se_crt_import(&c,&crt,SE_CRT_MEMSET)==SE_MEMORY);
    enter(&c,2,0);require(se_crt_import(&c,&crt,SE_CRT_ARGV)==SE_TARGET);
    puts("{\"passed\":true,\"initterm_null_skip\":true,\"initterm_e_short_circuit\":true,\"win64_shadow_and_alignment\":true,\"unknown_callback_fails\":true,\"atexit_lifo_and_capacity\":true,\"atexit_capacity\":16384,\"startup_vectors_survive_capacity\":true,\"argv_env_guest_pointers\":true,\"fmode_validation\":true,\"locale_state\":true,\"slist_alignment\":true}");return 0;
}
