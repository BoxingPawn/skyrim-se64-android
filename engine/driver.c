/* Private differential harness template; inserted symbols, never game bytes. */
#include <stdio.h>
#include <stdlib.h>
#include "translated.c"

static int (*const functions[])(SeCpu *)={
/* FUNCTION_TABLE */
};
static int read_exact(FILE *f,void *p,size_t n){return fread(p,1,n,f)==n;}
static int write_exact(FILE *f,const void *p,size_t n){return fwrite(p,1,n,f)==n;}
int main(int argc,char **argv){
    if(argc!=4){fprintf(stderr,"usage: driver image.bin input.bin output.bin\n");return 2;}
    FILE *image=fopen(argv[1],"rb"),*in=fopen(argv[2],"rb"),*out=fopen(argv[3],"wb");
    if(!image||!in||!out)return 3;
    if(fseek(image,0,SEEK_END)!=0)return 3;long image_size=ftell(image);
    if(image_size<=0||fseek(image,0,SEEK_SET)!=0)return 3;
    uint8_t *image_bytes=malloc((size_t)image_size),objects[4096],stack[4096];
    if(!image_bytes||!read_exact(image,image_bytes,(size_t)image_size))return 3;
    SeRegion regions[]={
        {/* IMAGE_BASE */,(uint64_t)image_size,image_bytes,0},
        {UINT64_C(0x200000000),4096,objects,1},
        {UINT64_C(0x300000000),4096,stack,1}
    };
    uint64_t header[18],result[20],count=0;
    while(1){
        size_t n=fread(header,1,sizeof(header),in);if(!n)break;if(n!=sizeof(header))return 4;
        SeCpu c={0};c.flags=header[1];c.defined_flags=ARITH;
        c.dispatch=se_dispatch;c.call_limit=32;
        memcpy(c.r,header+2,sizeof(c.r));c.regions=regions;c.region_count=3;c.step_limit=4096;
        if(!read_exact(in,c.xmm,sizeof(c.xmm))||!read_exact(in,objects,4096)||!read_exact(in,stack,4096))return 4;
        if(header[0]>=sizeof(functions)/sizeof(*functions))return 4;
        int rc=functions[header[0]](&c);if(rc)c.error=rc;
        if(!c.error&&c.rip!=UINT64_C(0x7000000000))c.error=SE_TARGET;
        result[0]=(uint64_t)c.error;result[1]=c.rip;result[2]=c.flags;result[3]=c.defined_flags;
        memcpy(result+4,c.r,sizeof(c.r));
        if(!write_exact(out,result,sizeof(result))||!write_exact(out,c.xmm,sizeof(c.xmm))||
           !write_exact(out,objects,4096)||!write_exact(out,stack,4096))return 5;
        ++count;
    }
    free(image_bytes);fclose(image);fclose(in);if(fclose(out)!=0)return 5;
    fprintf(stderr,"completed %llu cases\n",(unsigned long long)count);return 0;
}
