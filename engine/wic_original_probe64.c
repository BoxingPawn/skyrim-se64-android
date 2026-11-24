/* Isolated ORIGINAL helper fixture, not a cold game continuation. Requires
 * private generated original-wic.c (verify_wic_original64.py) and image.bin.
 * Original function arguments are synthetic caller inputs; no original
 * callee/register/branch/return substitution is permitted. Only the ordinary
 * CoCreateInstance IAT is bound to our typed import, as a real PE loader does.
 * Other guest callees must execute their lifted original bodies or stop. */
#include "check_support64.h"
#include "wic64.h"
#if !defined(__ANDROID__)
#include <png.h>
#endif
#ifndef SE64_WIC_ORIGINAL_GENERATED
#error define SE64_WIC_ORIGINAL_GENERATED to the PRIVATE original-wic.c
#endif
#include SE64_WIC_ORIGINAL_GENERATED
static SeHeap heap;static SeCrt crt;static SeWic64 wic;static SeGlobalMemory64 gmem;static SeIstreamState64 streams;
static SeComProcess process;static SeComThread thread;static unsigned original_calls,com_calls,create_calls,original_entries[5];
static int dispatch(SeCpu*c,uint64_t target){
 if(target==UINT64_C(0x7001000c30)){++create_calls;require(c->rip==UINT64_C(0x140e5cc60)&&se_winarg(c,4)==UINT64_C(0x14328e148));printf("ORIGINAL_WIC_ACTIVATION pc=0x%llx output64=0x%llx\n",(unsigned long long)c->rip,(unsigned long long)se_winarg(c,4));return se_wic_create64(c,&wic,&thread,thread.thread);}
 if(se_wic_is_thunk64(target)){++com_calls;return se_wic_dispatch64(c,&wic,target);}
 ++original_calls;
 switch(target){
 case UINT64_C(0x140e5ca50):++original_entries[0];return se_f_140e5ca50(c);
 case UINT64_C(0x140e5cb00):++original_entries[1];return se_f_140e5cb00(c);
 case UINT64_C(0x140e5cc30):++original_entries[2];return se_f_140e5cc30(c);
 case UINT64_C(0x140e63820):++original_entries[3];return se_f_140e63820(c);
 case UINT64_C(0x140e63da0):++original_entries[4];return se_f_140e63da0(c);
 default:fprintf(stderr,"original WIC unexpected target=0x%llx pc=0x%llx\n",(unsigned long long)target,(unsigned long long)c->rip);return c->error=SE_TARGET;
 }
}
static void png_ref(const uint8_t*p,size_t n,const uint8_t*rgba,unsigned w,unsigned h){
#if defined(__ANDROID__)
 /* HOST independently verifies through libpng; Android compile/link keeps
  * the fixture free of any new bundled library, using the tested provider. */
 SeWicImage64 out={0};unsigned kind=0;require(!se_wic_decode_native64(p,n,&out,&kind));require(kind==1&&out.width==w&&out.height==h&&!memcmp(out.rgba,rgba,(size_t)w*h*4));se_wic_image_free64(&out);
#else
 png_image image;memset(&image,0,sizeof image);image.version=PNG_IMAGE_VERSION;require(png_image_begin_read_from_memory(&image,p,n));require(image.width==w&&image.height==h);image.format=PNG_FORMAT_RGBA;uint8_t*out=malloc(PNG_IMAGE_SIZE(image));require(out);require(png_image_finish_read(&image,NULL,out,0,NULL));require(!memcmp(out,rgba,(size_t)w*h*4));free(out);png_image_free(&image);
#endif
}
int main(int argc,char**argv){
 if(argc!=2)return 2;FILE*f=fopen(argv[1],"rb");require(f);require(!fseek(f,0,SEEK_END));long size=ftell(f);require(size>0);rewind(f);uint8_t*image=malloc((size_t)size);require(image&&fread(image,1,(size_t)size,f)==(size_t)size);fclose(f);
 SeCpu c=se_test_setup();SeRegion regions[3]={se_test_regions[0],se_test_regions[1],{UINT64_C(0x140000000),(uint64_t)size,image,1}};c.regions=regions;c.region_count=3;require(!se_heap_attach(&c,&heap,SE_TEST_HEAPBASE,UINT64_C(1)<<20));
 require(se_gmem_setup64(&gmem,&heap,UINT64_C(0x900000000)));require(!se_istream_setup64(&c,&streams,&heap,&gmem));require(!se_wic_setup64(&c,&wic,&heap,UINT64_C(0x7d6b000000),&streams,NULL,NULL));
 uint64_t scratch=se_heap_malloc(&c,NULL,&heap,1024);require(scratch);se_store(&c,UINT64_C(0x141751380),UINT64_C(0x7001000c30),8);se_store(&c,UINT64_C(0x14328e148),0,8);
 require(!se_com_setup(&process));require(!se_com_attach(&process,&thread,UINT64_C(0x100000005)));se_test_arg(&c,0,0);se_test_arg(&c,1,0);require(!se_com_import(&c,&thread,SE_COM_INITIALIZE_EX));
 for(unsigned container=1;container<=2;++container){
  const unsigned w=3,h=2;uint8_t rgba[w*h*4],bgra[w*h*4];for(unsigned j=0;j<w*h;++j){rgba[j*4]=13+j*31;rgba[j*4+1]=19+j*17;rgba[j*4+2]=31+j*7;rgba[j*4+3]=17+j*29;bgra[j*4]=rgba[j*4+2];bgra[j*4+1]=rgba[j*4+1];bgra[j*4+2]=rgba[j*4];bgra[j*4+3]=rgba[j*4+3];}
  c=se_test_heap_setup(&heap);memcpy(se_ptr(&c,scratch+0x100,sizeof bgra,1),bgra,sizeof bgra);memcpy(se_ptr(&c,scratch+0x80,16,1),container==1?se_wic_guid_png64:se_wic_guid_bmp64,16);
  se_store(&c,scratch,w,8);se_store(&c,scratch+8,h,8);se_store(&c,scratch+16,87,4); /* DXGI_FORMAT_B8G8R8A8_UNORM */
  se_store(&c,scratch+24,w*4,8);se_store(&c,scratch+32,sizeof bgra,8);se_store(&c,scratch+40,scratch+0x100,8);
  se_test_arg(&c,0,0);se_test_arg(&c,1,1);se_test_arg(&c,2,scratch+0x70);require(!se_create_stream_on_hglobal_import64(&c,&streams));uint64_t stream=se_load(&c,scratch+0x70,8);
  c=se_test_heap_setup(&heap);c.r[4]-=8;se_store(&c,c.r[4],SE_TEST_RET,8);se_test_arg(&c,0,scratch);se_test_arg(&c,1,0);se_test_arg(&c,2,scratch+0x80);se_test_arg(&c,3,stream);c.dispatch=dispatch;c.call_limit=64;c.step_limit=100000;c.mxcsr=0x1f80;SeCpu before=c;
  int rc=dispatch(&c,UINT64_C(0x140e63da0));if(rc)fprintf(stderr,"original WIC status=%d rip=0x%llx steps=%llu\n",rc,(unsigned long long)c.rip,(unsigned long long)c.steps);require(!rc&&!c.error&&c.r[0]==0&&c.rip==SE_TEST_RET&&c.r[4]==before.r[4]+8);
  const unsigned nv[]={3,5,6,7,12,13,14,15};for(unsigned j=0;j<sizeof nv/sizeof nv[0];++j)require(c.r[nv[j]]==before.r[nv[j]]);for(unsigned j=6;j<16;++j)require(!memcmp(c.xmm[j],before.xmm[j],16));require(c.last_error==before.last_error);
  SeIstreamHg64*i=se_istream_find64(&streams,stream);require(i&&i->refs==1&&i->size>54&&i->pos==i->size);SeGlobalBlock64*b=se_gmem_find64(&gmem,i->handle);require(b);uint8_t*encoded=se_ptr(&c,b->pointer,b->bytes,0);require(!c.error);
  if(container==1)png_ref(encoded,b->bytes,rgba,w,h);else{SeWicImage64 out={0};unsigned got=0;require(!se_wic_decode_native64(encoded,b->bytes,&out,&got));require(got==2&&out.alpha&&!memcmp(out.rgba,rgba,sizeof rgba));se_wic_image_free64(&out);}
  se_wic_release64(&c,&wic,stream);require(!c.error);printf("ORIGINAL_WIC_HELPER_PASS container=%u original_steps=%llu total_typed_calls=%u\n",container,(unsigned long long)c.steps,com_calls);
 }
 require(create_calls==1&&original_calls==8&&com_calls==27);require(original_entries[0]==2&&original_entries[1]==0&&original_entries[2]==2&&original_entries[3]==2&&original_entries[4]==2);printf("ORIGINAL_ENTERED 140e5ca50=2 140e5cb00=0 140e5cc30=2 140e63820=2 140e63da0=2; generated bodies are not coverage\n");unsigned live=0;for(unsigned j=0;j<wic.used;++j)live+=wic.objects[j].refs!=0;require(live==1);uint64_t factory=se_load(&c,UINT64_C(0x14328e148),8);se_wic_release64(&c,&wic,factory);se_wic_destroy64(&wic);require(!se_com_import(&c,&thread,SE_COM_UNINITIALIZE));require(!se_com_destroy(&process));se_heap_destroy(&heap);free(image);
 printf("PASS isolated original WIC helper 2 cases, original calls=%u factory activations=%u typed calls=%u; no game continuation\n",original_calls,create_calls,com_calls);return 0;
}
