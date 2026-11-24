/* Non-game verification harness for a generated bundle. */
#include "body_loader64.h"
#include <dlfcn.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint64_t target; const char *image_sha256; const char *source_sha256; const SeBodyAbi64 *(*abi)(void); SeBodyEntry64 entry; } Record;
typedef const Record *(*Find)(uint64_t);
typedef size_t (*Count)(void);
typedef const char *(*Runtime)(void);
int main(int argc,char **argv){
 if(argc!=3)return 2;void *h=dlopen(argv[1],RTLD_LAZY|RTLD_LOCAL);if(!h){fprintf(stderr,"dlopen: %s\n",dlerror());return 3;}
 Find find=NULL;Count count=NULL;Runtime runtime=NULL;void *p=dlsym(h,"se_body_bundle_find64");memcpy(&find,&p,sizeof(find));p=dlsym(h,"se_body_bundle_count64");memcpy(&count,&p,sizeof(count));p=dlsym(h,"se_body_bundle_runtime_sha256");memcpy(&runtime,&p,sizeof(runtime));
 if(!find||!count||!runtime||!count()||strlen(runtime())!=64)return 4;
 size_t n=count(),checked=0;
 /* Probe deterministic original entrypoints from the source manifest file. */
 FILE *f=fopen(argv[2],"r");if(!f){fprintf(stderr,"cannot read bundle manifest %s\n",argv[2]);return 5;}
 char line[1024],image[65]={0},source[65]={0};unsigned long long target=0;int have_target=0;
 while(fgets(line,sizeof(line),f)){
  if(sscanf(line," \"target\": \"0x%llx\"",&target)==1){have_target=1;continue;}
  if(have_target&&sscanf(line," \"image_sha256\": \"%64[0-9a-f]\"",image)==1)continue;
  if(have_target&&sscanf(line," \"source_sha256\": \"%64[0-9a-f]\"",source)==1){
   const Record *r=find((uint64_t)target);if(!r||r->target!=(uint64_t)target||!r->abi||!r->entry)return 6;
   char symbol_name[64];snprintf(symbol_name,sizeof(symbol_name),"se_body_entry_body_%016llx",target);
   void *symbol=dlsym(h,symbol_name);SeBodyEntry64 expected_entry=NULL;memcpy(&expected_entry,&symbol,sizeof(expected_entry));
   if(!expected_entry||expected_entry!=r->entry)return 9;
   const SeBodyAbi64 *a=r->abi();if(strcmp(r->image_sha256,image)||strcmp(r->source_sha256,source)||!se_body_manifest_ok64(a,(uint64_t)target,r->image_sha256,runtime(),r->source_sha256))return 7;
   if(!checked||checked%16==0)printf("verified target=0x%llx entry=%p image=%s source=%s\n",target,(void*)r->entry,image,source);
   ++checked;have_target=0;image[0]=source[0]=0;
  }
 }
 fclose(f);if(!checked||checked!=n)return 8;printf("bundle ABI/table OK: %zu targets, %zu checked, runtime=%s\n",n,checked,runtime());return 0;
}
