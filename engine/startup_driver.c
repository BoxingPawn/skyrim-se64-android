/* Private entry-to-CRT oracle harness template. Stops at the untranslated CRT. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include "platform_posix.h"
#include "startup.c"
#define IMAGE_BASE /* IMAGE_BASE */
#define ENTRY /* ENTRY */
#define CRT /* CRT */
#define COOKIE /* COOKIE */
#define COMPLEMENT /* COMPLEMENT */
static uint64_t fixture[5];
static uint64_t fixture_time(void *p){(void)p;return fixture[1];}
static uint64_t fixture_thread(void *p){(void)p;return fixture[2];}
static uint64_t fixture_process(void *p){(void)p;return fixture[3];}
static uint64_t fixture_counter(void *p){(void)p;return fixture[4];}
static SePlatform platform;
static int startup_dispatch(SeCpu *c,uint64_t target){switch(target){
/* DISPATCH */
default:c->rip=target;c->error=SE_TARGET;return c->error;
}}
int main(int argc,char **argv){
    if(argc!=4&&argc!=5)return 2;
    FILE *image=fopen(argv[1],"rb"),*input=fopen(argv[2],"rb"),*output=fopen(argv[3],"wb");
    if(!image||!input||!output)return 3;
    if(fseek(image,0,SEEK_END)!=0)return 3;long size=ftell(image);
    if(size<=0||fseek(image,0,SEEK_SET)!=0)return 3;
    uint8_t *bytes=malloc((size_t)size),stack[16384];
    if(!bytes||fread(bytes,1,(size_t)size,image)!=(size_t)size)return 3;
    platform=(SePlatform){NULL,fixture_time,fixture_thread,fixture_process,fixture_counter};
    if(argc==5){if(strcmp(argv[4],"--live-posix"))return 2;platform=se_posix_platform();}
    SeRegion regions[]={{IMAGE_BASE,(uint64_t)size,bytes,1},{UINT64_C(0x300000000),sizeof(stack),stack,1}};
    while(1){
        size_t n=fread(fixture,1,sizeof(fixture),input);if(!n)break;if(n!=sizeof(fixture))return 4;
        memset(stack,0,sizeof(stack));SeCpu c={0};c.regions=regions;c.region_count=2;
        c.flags=2;c.defined_flags=ARITH;c.dispatch=startup_dispatch;c.step_limit=4096;c.call_limit=32;
        c.r[4]=UINT64_C(0x300002008);se_store(&c,c.r[4],UINT64_C(0x7000000000),8);
        se_store(&c,COOKIE,fixture[0],8);se_store(&c,COMPLEMENT,0,8);
        int rc=startup_dispatch(&c,ENTRY);
        uint64_t result[22]={(uint64_t)rc,c.rip,c.flags,c.defined_flags};
        memcpy(result+4,c.r,sizeof(c.r));result[20]=se_load(&c,COOKIE,8);result[21]=se_load(&c,COMPLEMENT,8);
        if(fwrite(result,1,sizeof(result),output)!=sizeof(result)||fwrite(stack,1,sizeof(stack),output)!=sizeof(stack))return 5;
        if(rc!=SE_TARGET||c.rip!=CRT)return 6;
    }
    free(bytes);fclose(image);fclose(input);if(fclose(output)!=0)return 5;return 0;
}
