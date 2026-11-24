/* Real pthread concurrency, independent of original-code startup fixtures. */
#include <stdio.h>
#include <stdlib.h>
#include "win64.h"
#define BASE UINT64_C(0x500000000)
#define CS (BASE+0x100)
#define CV (BASE+0x200)
#define require(b) do {if(!(b)){fprintf(stderr,"failed line %u: %s\n",__LINE__,#b);abort();}}while(0)
static SeWin win;
static uint8_t memory[4096];
static SeRegion region={BASE,sizeof(memory),memory,1};
static unsigned counter,ready,generation,finished;
static SeCpu cpu(void){SeCpu c={0};c.regions=&region;c.region_count=1;return c;}
static uint64_t fixture_tid(void *p){return *(const uint32_t *)p;}
static void *increment(void *arg){
    (void)arg;SeCpu c=cpu();
    for(unsigned i=0;i<20000;++i){
        require(se_win_enter(&c,&win,CS,0));
        require(se_win_enter(&c,&win,CS,1));
        require(se_load(&c,CS+12,4)==2);
        ++counter;
        require(!se_win_leave(&c,&win,CS));require(!se_win_leave(&c,&win,CS));
    }
    require(!c.error);return NULL;
}
static void *blocked_try(void *arg){
    (void)arg;SeCpu c=cpu();require(!se_win_enter(&c,&win,CS,1)&&!c.error);
    se_win_error(&c,123);require(c.last_error==123);return NULL;
}
static void *waiter(void *arg){
    (void)arg;SeCpu c=cpu();require(se_win_enter(&c,&win,CS,0));
    ++ready;require(!se_win_wake(&c,&win,CV,1));
    while(!generation)require(se_win_sleep_cv(&c,&win,CV,CS,5000));
    ++finished;require(!se_win_leave(&c,&win,CS));require(!c.error);return NULL;
}
static void wide(SeCpu *c,uint64_t address,const char *s){
    do {se_store(c,address,(unsigned char)*s,2);address+=2;}while(*s++);
}
int main(void){
    require(!se_win_setup(&win,UINT64_C(0x140000000)));SeCpu c=cpu();
    require(se_win_init_cs(&c,&win,CS,4000));require(se_load(&c,CS+8,4)==UINT32_MAX);
    require(se_load(&c,CS+32,8)==4000);
    pthread_t threads[4];
    require(se_win_enter(&c,&win,CS,0));
    require(!pthread_create(&threads[0],NULL,blocked_try,NULL));require(!pthread_join(threads[0],NULL));
    require(!c.last_error);require(!se_win_leave(&c,&win,CS));
    for(unsigned i=0;i<4;++i)require(!pthread_create(&threads[i],NULL,increment,NULL));
    for(unsigned i=0;i<4;++i)require(!pthread_join(threads[i],NULL));
    require(counter==80000&&se_load(&c,CS+12,4)==0);
    /* Static zero CV initialization, predicate loops and wake-all with four
       actual waiters; timeout must return with the CS acquired again. */
    for(unsigned i=0;i<4;++i)require(!pthread_create(&threads[i],NULL,waiter,NULL));
    require(se_win_enter(&c,&win,CS,0));
    while(ready!=4)require(se_win_sleep_cv(&c,&win,CV,CS,5000));
    generation=1;require(!se_win_wake(&c,&win,CV,1));require(!se_win_leave(&c,&win,CS));
    for(unsigned i=0;i<4;++i)require(!pthread_join(threads[i],NULL));require(finished==4);
    uint32_t identity=0xf2345678;win.thread_id=fixture_tid;win.context=&identity;
    require(se_win_enter(&c,&win,CS,0)&&se_load(&c,CS+16,8)==identity);
    require(!se_win_leave(&c,&win,CS));win.thread_id=NULL;win.context=NULL;
    require(se_win_enter(&c,&win,CS,0));
    require(!se_win_sleep_cv(&c,&win,CV,CS,10)&&c.last_error==1460&&!c.error);
    require(se_load(&c,CS+12,4)==1&&se_load(&c,CS+16,8)==se_win_tid());
    require(se_win_enter(&c,&win,CS,1));
    require(!se_win_sleep_cv(&c,&win,CV,CS,0)&&c.last_error==87);
    require(se_load(&c,CS+12,4)==2);
    require(!se_win_leave(&c,&win,CS));require(!se_win_leave(&c,&win,CS));
    wide(&c,BASE+0x300,"KeRnEl32.DlL");require(se_win_module(&c,&win,BASE+0x300)==SE_WIN_MODULE);
    require(se_win_module(&c,&win,0)==UINT64_C(0x140000000));
    wide(&c,BASE+0x300,"absent.dll");require(!se_win_module(&c,&win,BASE+0x300)&&c.last_error==126);
    require(se_win_export(&win,"InitializeConditionVariable",UINT64_C(0x7001010000)));
    memcpy(memory+0x400,"InitializeConditionVariable",28);
    require(se_win_proc(&c,&win,SE_WIN_MODULE,BASE+0x400)==UINT64_C(0x7001010000));
    require(!se_win_proc(&c,&win,SE_WIN_MODULE,7)&&c.last_error==127);
    memory[0x400]='?';require(!se_win_proc(&c,&win,SE_WIN_MODULE,BASE+0x400)&&c.last_error==127);
    /* Register guest filter tokens, never install/call a host function pointer. */
    c.r[4]=BASE+0xe08;se_store(&c,c.r[4],UINT64_C(0x7000000000),8);c.r[1]=UINT64_C(0x14153d070);
    require(!se_win_import(&c,&win,SE_WIN_SET_EXCEPTION_FILTER)&&!c.r[0]&&win.unhandled_filter==UINT64_C(0x14153d070));
    c.r[4]=BASE+0xe08;c.r[1]=0;
    require(!se_win_import(&c,&win,SE_WIN_SET_EXCEPTION_FILTER)&&c.r[0]==UINT64_C(0x14153d070)&&!win.unhandled_filter);
    c.r[4]=BASE+0xe08;c.r[1]=BASE+0x500;
    require(!se_win_import(&c,&win,SE_WIN_INIT_CS_VOID)&&!c.r[0]&&se_load(&c,BASE+0x508,4)==UINT32_MAX&&se_load(&c,BASE+0x520,8)==0);
    require(se_win_enter(&c,&win,BASE+0x500,0)&&!se_win_leave(&c,&win,BASE+0x500));
    require(!c.error);require(!se_win_destroy(&win));
    puts("{\"passed\":true,\"threads\":4,\"protected_increments\":80000,\"recursive_try_and_foreign_busy\":true,\"wake_all_waiters\":4,\"timeout_reacquires\":true,\"invalid_recursion_preserves_owner\":true,\"thread_local_last_error\":true,\"module_and_export_64bit\":true}");
    return 0;
}
