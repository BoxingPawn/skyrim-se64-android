/* Typed guest WIC, independently implemented. Bounded lossless BMP/PNG
 * profile; no registry lies/fake COM success. Owner calls only while holding
 * the process guest execution turn. Tables/cells are allocated LAZILY after
 * the strict prefix; setup must never be injected before prefix capture.
 * No edits to SeCpu or codegen. All guest pointers remain full-width.
 * See docs-wic64.md for exact profile, source evidence and root integration. */
#ifndef SE64_WIC64_H
#define SE64_WIC64_H
#include "abi.h"
#include "com64.h"
#include "heap64.h"
#include "directory64.h"
#include "istream_hglobal64.h"
#include "wic_native64.h"
#include "wic_guids64.h"
#include <math.h>
#define SE_WIC_THUNK64 UINT64_C(0x7f45000000)
enum {W64_FACTORY,W64_STREAM,W64_DECODER,W64_DECODEFRAME,W64_ENCODER,W64_ENCODEFRAME,W64_CONVERTER,W64_BITMAP,W64_PIXELINFO,W64_ENCODERINFO,W64_PROPERTY,W64_KINDS};
enum {W64_RGB=1,W64_BGR,W64_RGBA,W64_BGRA,W64_BGRX};
enum {W64_MAX=128,W64_SLOTS=32,W64_BYTES=0x4000};
#define W64_INVALID UINT32_C(0x80070057)
#define W64_POINTER UINT32_C(0x80004003)
#define W64_NOINTERFACE UINT32_C(0x80004002)
#define W64_OOM UINT32_C(0x8007000e)
#define W64_STATE UINT32_C(0x88982f04)
#define W64_BADIMAGE UINT32_C(0x88982f60)
#define W64_COMPONENT UINT32_C(0x88982f50)
#define W64_FRAME_MISSING UINT32_C(0x88982f62)
#define W64_PALETTE UINT32_C(0x88982f45)
#define W64_BUFFER UINT32_C(0x88982f8c)
#define W64_UNSUPPORTED_OPERATION UINT32_C(0x88982f81)
#define W64_INSUFFICIENT UINT32_C(0x8007007a)
typedef struct {
 uint64_t object,parent,stream,borrowed;uint32_t refs,kind,format,container,initialized,committed,lines,v5;
 int fd;uint64_t size,pos;SeWicImage64 image;double dpi_x,dpi_y;
}SeWicObject64;
typedef struct {
 SeHeap*heap;SeIstreamState64*streams;const SeFolders64*folders;const char*cwd;
 uint64_t base;unsigned used;uint8_t guest[W64_BYTES];SeWicObject64 objects[W64_MAX];
}SeWic64;
static inline int se_wic_is_thunk64(uint64_t t){return t>=SE_WIC_THUNK64&&t<SE_WIC_THUNK64+W64_KINDS*W64_SLOTS*16u;}
static inline int se_wic_eq64(const void*a,const void*b){return !memcmp(a,b,16);}
static inline unsigned se_wic_format64(const uint8_t*g){
 if(se_wic_eq64(g,se_wic_guid_rgb64))return W64_RGB;if(se_wic_eq64(g,se_wic_guid_bgr64))return W64_BGR;
 if(se_wic_eq64(g,se_wic_guid_rgba64))return W64_RGBA;if(se_wic_eq64(g,se_wic_guid_bgra64))return W64_BGRA;
 if(se_wic_eq64(g,se_wic_guid_bgrx64))return W64_BGRX;return 0;
}
static inline const uint8_t*se_wic_pixel_guid64(unsigned f){return f==W64_RGB?se_wic_guid_rgb64:f==W64_BGR?se_wic_guid_bgr64:f==W64_RGBA?se_wic_guid_rgba64:f==W64_BGRA?se_wic_guid_bgra64:se_wic_guid_bgrx64;}
static inline unsigned se_wic_bpp64(unsigned f){return f==W64_RGB||f==W64_BGR?3:4;}
static inline SeWicObject64*se_wic_find64(SeWic64*s,uint64_t a){
 if(!s||a<s->base+0x1000||(a-s->base-0x1000)%16)return NULL;uint64_t i=(a-s->base-0x1000)/16;
 return i<s->used&&s->objects[i].refs?&s->objects[i]:NULL;
}
static inline int se_wic_setup64(SeCpu*c,SeWic64*s,SeHeap*heap,uint64_t base,SeIstreamState64*streams,const SeFolders64*folders,const char*cwd){
 if(c->error)return c->error;if(!s||!heap||!base||(base&4095)||base>UINT64_MAX-W64_BYTES)return c->error=SE_TARGET;
 memset(s,0,sizeof*s);s->heap=heap;s->base=base;s->streams=streams;s->folders=folders;s->cwd=cwd;
 if(se_heap_map(c,heap,base,W64_BYTES,s->guest,0))return c->error;
 for(unsigned k=0;k<W64_KINDS;++k)for(unsigned j=0;j<W64_SLOTS;++j)se_store(c,base+k*256+j*8,SE_WIC_THUNK64+(k*W64_SLOTS+j)*16u,8);
 return c->error;
}
static inline int se_wic_room64(SeCpu*c,SeWic64*s,unsigned count){if(!s||!s->base||count>W64_MAX-s->used)return c->error=SE_TARGET;return 0;}
static inline SeWicObject64*se_wic_new64(SeCpu*c,SeWic64*s,unsigned kind){
 if(se_wic_room64(c,s,1))return NULL;unsigned i=s->used++;SeWicObject64*o=&s->objects[i];memset(o,0,sizeof*o);
 o->object=s->base+0x1000+i*16;o->kind=kind;o->refs=1;o->fd=-1;o->dpi_x=o->dpi_y=96.0;
 se_store(c,o->object,s->base+kind*256,8);return o;
}
static inline int se_wic_pin64(SeCpu*c,SeWic64*s,uint64_t a){
 SeWicObject64*o=se_wic_find64(s,a);if(o){if(o->refs==UINT32_MAX)return c->error=SE_TARGET;++o->refs;return 0;}
 SeIstreamHg64*i=se_istream_find64(s->streams,a);if(!i||i->refs==UINT32_MAX)return c->error=SE_TARGET;++i->refs;return 0;
}
static inline void se_wic_release64(SeCpu*c,SeWic64*s,uint64_t a){
 SeWicObject64*o=se_wic_find64(s,a);if(!o){SeIstreamHg64*i=se_istream_find64(s->streams,a);if(!i){c->error=SE_TARGET;return;}if(!--i->refs)se_istream_close64(c,s->streams,i);return;}
 if(--o->refs)return;if(o->fd>=0)close(o->fd);o->fd=-1;se_wic_image_free64(&o->image);se_store(c,o->object,0,8);
 if(o->parent)se_wic_release64(c,s,o->parent);if(o->stream)se_wic_release64(c,s,o->stream);
}
static inline void se_wic_destroy64(SeWic64*s){if(!s)return;for(unsigned i=0;i<s->used;++i){SeWicObject64*o=s->objects+i;if(o->fd>=0)close(o->fd);se_wic_image_free64(&o->image);o->fd=-1;o->refs=0;}}
static inline int se_wic_output64(SeCpu*c,uint64_t p,size_t n){if(!p)return 0;return se_ptr(c,p,n,1)!=NULL;}
static inline int se_wic_codec_hr64(SeCpu*c,int rc){if(rc==SE_WIC_CODEC_PROFILE64){c->error=SE_TARGET;return 0;}return rc==SE_WIC_CODEC_OOM64?W64_OOM:rc?W64_BADIMAGE:0;}
static inline int se_wic_create64(SeCpu*c,SeWic64*s,SeComThread*t,uint64_t logical){
 if(c->error)return c->error;uint64_t g=se_winarg(c,0),outer=se_winarg(c,1),ctx=se_winarg(c,2),iid=se_winarg(c,3),out=se_winarg(c,4);
 if(c->error)return c->error;const uint8_t*a=se_ptr(c,g,16,0),*b=se_ptr(c,iid,16,0);if(c->error)return c->error;
 if(!a||!b||!se_wic_eq64(a,se_wic_guid_factory_class64))return c->error=SE_TARGET;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 if(!t||!t->process||!t->references||t->thread!=logical||!pthread_equal(t->owner,pthread_self())||outer||(uint32_t)ctx!=1)return c->error=SE_TARGET;
 if(!out)return se_crt_return(c,W64_POINTER);if(!se_wic_output64(c,out,8))return c->error;
 if(!se_wic_eq64(b,se_wic_guid_factory64)&&!se_wic_eq64(b,se_wic_guid_unknown64)){se_store(c,out,0,8);return se_crt_return(c,W64_NOINTERFACE);}
 if(se_wic_room64(c,s,1))return c->error;SeWicObject64*o=se_wic_new64(c,s,W64_FACTORY);se_store(c,out,o->object,8);return se_crt_return(c,0);
}
/* Borrowed guest-memory streams are fixed size. HGLOBAL streams grow using
 * their existing registry; native files use positioned I/O and our own cursor. */
static inline int se_wic_stream_bytes64(SeCpu*c,SeWic64*s,uint64_t a,uint8_t**data,size_t*n){
 SeIstreamHg64*i=se_istream_find64(s->streams,a);SeWicObject64*o=se_wic_find64(s,a);uint64_t size=0,pos=0;
 if(i){size=i->size;pos=i->pos;}else if(o&&o->kind==W64_STREAM&&o->initialized){size=o->size;pos=o->pos;}else return c->error=SE_TARGET;
 if(size<pos||size-pos>SE_WIC_FILE_LIMIT64)return c->error=SE_TARGET;*n=(size_t)(size-pos);*data=malloc(*n?*n:1);if(!*data)return W64_OOM;
 if(i){SeGlobalBlock64*b=se_gmem_find64(s->streams->gmem,i->handle);if(!b){free(*data);*data=NULL;return c->error=SE_TARGET;}
  const uint8_t*p=*n?se_ptr(c,b->pointer+pos,*n,0):NULL;if(c->error){free(*data);*data=NULL;return c->error;}if(*n)memcpy(*data,p,*n);
 }else if(o->fd>=0){size_t got=0;while(got<*n){ssize_t r=pread(o->fd,*data+got,*n-got,(off_t)(pos+got));if(r<0&&errno==EINTR)continue;if(r<=0){free(*data);*data=NULL;return W64_BADIMAGE;}got+=(size_t)r;}
 }else{const uint8_t*p=*n?se_ptr(c,o->borrowed+pos,*n,0):NULL;if(c->error){free(*data);*data=NULL;return c->error;}if(*n)memcpy(*data,p,*n);}
 return 0;
}
static inline int se_wic_stream_write64(SeCpu*c,SeWic64*s,uint64_t a,const uint8_t*data,size_t n){
 SeIstreamHg64*i=se_istream_find64(s->streams,a);SeWicObject64*o=se_wic_find64(s,a);
 if(i){if(n>SE_WIC_FILE_LIMIT64||i->pos>SE_WIC_FILE_LIMIT64-n)return c->error=SE_TARGET;
  uint64_t end=i->pos+n;if(end>i->size){
   /* HGLOBAL's allocator reports Win32 LastError on OOM; WIC exposes an
    * HRESULT and must preserve both the caller cell and its actual TEB word. */
   uint32_t saved_error=c->last_error,saved_teb=0;
   if(c->gs_base){if(c->gs_base>UINT64_MAX-0x68||!se_ptr(c,c->gs_base+0x68,4,1))return c->error=c->error?c->error:SE_MEMORY;saved_teb=(uint32_t)se_load(c,c->gs_base+0x68,4);}
   int r=se_istream_resize64(c,s->streams,i,end);
   if(c->last_error!=saved_error){c->last_error=saved_error;if(c->gs_base)se_store(c,c->gs_base+0x68,saved_teb,4);}
   if(r)return r;
  }
  SeGlobalBlock64*b=se_gmem_find64(s->streams->gmem,i->handle);if(!b)return c->error=SE_TARGET;
  uint8_t*p=n?se_ptr(c,b->pointer+i->pos,n,1):NULL;if(c->error)return c->error;if(n)memcpy(p,data,n);i->pos=end;return 0;
 }
 if(!o||o->kind!=W64_STREAM||!o->initialized)return c->error=SE_TARGET;
 if(n>SE_WIC_FILE_LIMIT64||o->pos>SE_WIC_FILE_LIMIT64-n)return c->error=SE_TARGET;
 if(o->fd>=0){if(o->initialized!=2)return UINT32_C(0x80030005);size_t done=0;
  while(done<n){ssize_t r=pwrite(o->fd,data+done,n-done,(off_t)(o->pos+done));if(r<0&&errno==EINTR)continue;if(r<=0)return UINT32_C(0x80030070);done+=(size_t)r;}
 }else{if(o->pos>o->size||n>o->size-o->pos)return UINT32_C(0x80030070);uint8_t*p=n?se_ptr(c,o->borrowed+o->pos,n,1):NULL;if(c->error)return c->error;if(n)memcpy(p,data,n);}
 o->pos+=n;if(o->pos>o->size)o->size=o->pos;return 0;
}
/* Native path adapter: ASCII UTF-16 and owner-declared mappings only. Writes
 * create a NEW regular file. Existing-write/share/overwrite profiles stop
 * before truncation; no guest path is ever passed straight to native open. */
static inline int se_wic_open64(SeCpu*c,SeWic64*s,uint64_t path,uint32_t access,int*fd,uint64_t*size){
 if(!s->folders||!path||(access!=UINT32_C(0x40000000)&&access!=UINT32_C(0x80000000)))return c->error=SE_TARGET;
 char name[260];size_t n=0;for(;n<260;++n){uint64_t ch=se_load(c,path+n*2,2);if(c->error)return c->error;if(ch>127)return c->error=SE_TARGET;name[n]=(char)ch;if(!ch)break;}if(n==260)return c->error=SE_TARGET;
 if(n&&name[0]!='\\'&&name[0]!='/'&&!(n>1&&name[1]==':')){size_t k=s->cwd?strnlen(s->cwd,260):260;if(k==260||k+1+n>=260)return c->error=SE_TARGET;memmove(name+k+1,name,n+1);memcpy(name,s->cwd,k);name[k]='\\';}
 int writer=access==UINT32_C(0x40000000);if(se_save_scope_route64(c,name,writer?SE_SAVE_PATH_WRITE:SE_SAVE_PATH_READ))return c->error;
 char leaf[260];uint32_t err=0;const SeFolder64*mapping=NULL;int parent=se_folder_parent_path_map(c,s->folders,name,leaf,&err,&mapping);
 if(c->error)return c->error;if(parent<0)return (int)(UINT32_C(0x80070000)|err);
 if(writer&&!mapping->writable){close(parent);return (int)UINT32_C(0x80070005);}
 struct stat st;if(writer&&!fstatat(parent,leaf,&st,AT_SYMLINK_NOFOLLOW)){close(parent);return c->error=SE_TARGET;}
 if(writer&&errno!=ENOENT){close(parent);return c->error=SE_TARGET;}
 int f=openat(parent,leaf,(writer?O_WRONLY|O_CREAT|O_EXCL:O_RDONLY)|O_CLOEXEC|O_NOFOLLOW,0600);int e=errno;close(parent);
 if(f<0){uint32_t w=e==ENOENT?2:se_directory_error(e);if(!w)return c->error=SE_TARGET;return (int)(UINT32_C(0x80070000)|w);}
 if(fstat(f,&st)||!S_ISREG(st.st_mode)||st.st_size<0||(uint64_t)st.st_size>SE_WIC_FILE_LIMIT64){close(f);return c->error=SE_TARGET;}
 *fd=f;*size=(uint64_t)st.st_size;return 0;
}
static inline int se_wic_clone64(SeWicImage64*dst,const SeWicImage64*src){size_t n=(size_t)src->width*src->height*4;uint8_t*p=malloc(n?n:1);if(!p)return W64_OOM;memcpy(p,src->rgba,n);*dst=*src;dst->rgba=p;return 0;}
static inline const uint8_t*se_wic_iid64(unsigned kind){
 switch(kind){case W64_FACTORY:return se_wic_guid_factory64;case W64_STREAM:return se_wic_guid_stream64;case W64_DECODER:return se_wic_guid_decoder64;case W64_DECODEFRAME:return se_wic_guid_decodeframe64;case W64_ENCODER:return se_wic_guid_encoder64;case W64_ENCODEFRAME:return se_wic_guid_encodeframe64;case W64_CONVERTER:return se_wic_guid_converter64;case W64_BITMAP:return se_wic_guid_bitmap64;case W64_PIXELINFO:return se_wic_guid_pixelinfo264;case W64_ENCODERINFO:return se_wic_guid_encoderinfo64;case W64_PROPERTY:return se_wic_guid_property64;default:return NULL;}
}
static inline int se_wic_is_source64(unsigned k){return k==W64_DECODEFRAME||k==W64_BITMAP||k==W64_CONVERTER;}
static inline int se_wic_copy_pixels64(SeCpu*c,SeWicObject64*o,uint64_t rect,uint32_t stride,uint32_t size,uint64_t out){
 uint32_t x=0,y=0,w=o->image.width,h=o->image.height;
 if(!o->initialized||!o->image.rgba)return W64_STATE;
 if(rect){const uint8_t*r=se_ptr(c,rect,16,0);if(c->error)return c->error;int32_t a[4];memcpy(a,r,16);if(a[0]<0||a[1]<0||a[2]<=0||a[3]<=0)return W64_INVALID;x=(uint32_t)a[0];y=(uint32_t)a[1];w=(uint32_t)a[2];h=(uint32_t)a[3];
  if(x>o->image.width||w>o->image.width-x||y>o->image.height||h>o->image.height-y)return W64_INVALID;}
 unsigned b=se_wic_bpp64(o->format);uint64_t row=(uint64_t)w*b,need=(uint64_t)stride*(h-1)+row;
 if(stride<row||size<need||!out)return W64_INVALID;uint8_t*d=se_ptr(c,out,need,1);if(c->error)return c->error;
 for(uint32_t j=0;j<h;++j)for(uint32_t k=0;k<w;++k){const uint8_t*p=o->image.rgba+((size_t)(y+j)*o->image.width+x+k)*4;uint8_t*q=d+(size_t)j*stride+(size_t)k*b;int rev=o->format==W64_BGR||o->format==W64_BGRA||o->format==W64_BGRX;q[0]=p[rev?2:0];q[1]=p[1];q[2]=p[rev?0:2];if(b==4)q[3]=o->format==W64_BGRX?255:p[3];}
 return 0;
}
/* Conversion in this profile changes channel order/alpha presence only. No
 * palette quantisation or gamma/premultiply conversion is silently performed. */
static inline int se_wic_from_pixels64(SeCpu*c,SeWicImage64*image,unsigned f,uint32_t w,uint32_t h,uint32_t stride,uint32_t n,uint64_t pixels){
 if(!w||!h)return W64_INVALID;if(w>16384||h>16384||(uint64_t)w*h*4>SE_WIC_IMAGE_LIMIT64)return c->error=SE_TARGET;
 unsigned b=se_wic_bpp64(f);uint64_t row=(uint64_t)w*b,need=(uint64_t)stride*(h-1)+row;
 if(stride<row||n<need||!pixels)return W64_INVALID;const uint8_t*p=se_ptr(c,pixels,need,0);if(c->error)return c->error;
 uint8_t*rgba=malloc((size_t)w*h*4);if(!rgba)return W64_OOM;
 for(uint32_t y=0;y<h;++y)for(uint32_t x=0;x<w;++x){const uint8_t*q=p+(size_t)y*stride+(size_t)x*b;uint8_t*d=rgba+((size_t)y*w+x)*4;int rev=f==W64_BGR||f==W64_BGRA||f==W64_BGRX;d[0]=q[rev?2:0];d[1]=q[1];d[2]=q[rev?0:2];d[3]=f==W64_RGBA||f==W64_BGRA?q[3]:255;}
 *image=(SeWicImage64){w,h,f==W64_RGBA||f==W64_BGRA,rgba};return 0;
}
static inline int se_wic_factory64(SeCpu*c,SeWic64*s,unsigned slot){
 if(slot==14||slot==10){uint64_t out=se_winarg(c,1);if(c->error)return c->error;if(!out)return W64_INVALID;if(!se_wic_output64(c,out,8))return c->error;
  SeWicObject64*o=se_wic_new64(c,s,slot==14?W64_STREAM:W64_CONVERTER);if(!o)return c->error;se_store(c,out,o->object,8);return 0;}
 if(slot==6||slot==8){uint64_t guid=se_winarg(c,1),vendor=slot==8?se_winarg(c,2):0,out=se_winarg(c,slot==8?3:2);if(c->error)return c->error;
  if(!out||!guid)return W64_INVALID;if(!se_wic_output64(c,out,8))return c->error;const uint8_t*g=se_ptr(c,guid,16,0);if(c->error)return c->error;
  if(vendor)return c->error=SE_TARGET;unsigned f=slot==6?se_wic_format64(g):0,container=0;
  if(slot==8){if(se_wic_eq64(g,se_wic_guid_png64))container=SE_WIC_PNG64;else if(se_wic_eq64(g,se_wic_guid_bmp64))container=SE_WIC_BMP64;else return c->error=SE_TARGET;}
  if(slot==6&&!f)return c->error=SE_TARGET;
  SeWicObject64*o=se_wic_new64(c,s,slot==6?W64_PIXELINFO:W64_ENCODER);if(!o)return c->error;o->format=f;o->container=container;se_store(c,out,o->object,8);return 0;
 }
 if(slot==20){uint32_t w=(uint32_t)se_winarg(c,1),h=(uint32_t)se_winarg(c,2);uint64_t fmt=se_winarg(c,3);uint32_t stride=(uint32_t)se_winarg(c,4),n=(uint32_t)se_winarg(c,5);uint64_t p=se_winarg(c,6),out=se_winarg(c,7);
  if(c->error)return c->error;if(!out||!fmt)return W64_INVALID;if(!se_wic_output64(c,out,8))return c->error;const uint8_t*g=se_ptr(c,fmt,16,0);if(c->error)return c->error;unsigned f=se_wic_format64(g);if(!f)return c->error=SE_TARGET;
  if(se_wic_room64(c,s,1))return c->error;SeWicImage64 image={0};int hr=se_wic_from_pixels64(c,&image,f,w,h,stride,n,p);if(hr||c->error)return hr;
  SeWicObject64*o=se_wic_new64(c,s,W64_BITMAP);o->image=image;o->format=f;o->initialized=1;se_store(c,out,o->object,8);return 0;
 }
 if(slot==3||slot==4){uint64_t source=se_winarg(c,1),vendor=se_winarg(c,2);uint32_t access=slot==3?(uint32_t)se_winarg(c,3):0;
  uint32_t cache=(uint32_t)se_winarg(c,slot==3?4:3);uint64_t out=se_winarg(c,slot==3?5:4);if(c->error)return c->error;
  if(!out||!source)return W64_INVALID;if(!se_wic_output64(c,out,8))return c->error;if(vendor||cache>1||(slot==3&&access!=UINT32_C(0x80000000)))return c->error=SE_TARGET;
  if(se_wic_room64(c,s,1))return c->error;uint8_t*data=NULL;size_t n=0;int hr=0,fd=-1;uint64_t fs=0;
  if(slot==4){SeWicObject64*t=se_wic_find64(s,source);SeIstreamHg64*i=se_istream_find64(s->streams,source);if((t&&t->refs==UINT32_MAX)||(i&&i->refs==UINT32_MAX))return c->error=SE_TARGET;hr=se_wic_stream_bytes64(c,s,source,&data,&n);
  }else{hr=se_wic_open64(c,s,source,access,&fd,&fs);if(!hr&&!c->error){n=(size_t)fs;data=malloc(n?n:1);if(!data)hr=W64_OOM;else{size_t got=0;while(got<n){ssize_t r=read(fd,data+got,n-got);if(r<0&&errno==EINTR)continue;if(r<=0){hr=W64_BADIMAGE;break;}got+=(size_t)r;}}}if(fd>=0)close(fd);}
  if(hr||c->error){free(data);return hr;}SeWicImage64 image={0};unsigned container=0;int rc=se_wic_decode_native64(data,n,&image,&container);free(data);hr=se_wic_codec_hr64(c,rc);if(hr||c->error)return hr;
  SeWicObject64*o=se_wic_new64(c,s,W64_DECODER);o->image=image;o->container=container;o->initialized=1;o->dpi_x=image.dpi_x;o->dpi_y=image.dpi_y;
  if(slot==4){se_wic_pin64(c,s,source);o->stream=source;}se_store(c,out,o->object,8);return 0;
 }
 return c->error=SE_TARGET;
}
static inline int se_wic_stream64(SeCpu*c,SeWic64*s,SeWicObject64*o,unsigned slot){
 if(slot==15||slot==16){uint64_t p=se_winarg(c,1);uint32_t n=(uint32_t)se_winarg(c,2);if(c->error)return c->error;if(o->initialized)return W64_STATE;
  if(!p)return W64_INVALID;
  if(slot==16){if(!n)return W64_INVALID;if(n>SE_WIC_FILE_LIMIT64)return c->error=SE_TARGET;if(!se_ptr(c,p,n,1))return c->error;o->borrowed=p;o->size=n;o->initialized=3;return 0;}
  int fd=-1;uint64_t size=0;int hr=se_wic_open64(c,s,p,n,&fd,&size);if(hr||c->error)return hr;o->fd=fd;o->size=size;o->initialized=n==UINT32_C(0x40000000)?2:1;return 0;
 }
 if(!o->initialized)return W64_STATE;
 if(slot==5){int64_t move=(int64_t)se_winarg(c,1);uint32_t origin=(uint32_t)se_winarg(c,2);uint64_t out=se_winarg(c,3);if(c->error)return c->error;if(origin>2)return UINT32_C(0x80030001);if(out&&!se_wic_output64(c,out,8))return c->error;
  uint64_t base=origin==0?0:origin==1?o->pos:o->size,at;
  if(move<0){uint64_t mag=0-(uint64_t)move;if(mag>base)return UINT32_C(0x80030001);at=base-mag;}else{if((uint64_t)move>INT64_MAX-base)return UINT32_C(0x80030001);at=base+(uint64_t)move;}
  o->pos=at;if(out)se_store(c,out,at,8);return 0;
 }
 if(slot==3||slot==4){uint64_t p=se_winarg(c,1),done=se_winarg(c,3);uint32_t n=(uint32_t)se_winarg(c,2);if(c->error)return c->error;
  if((n&&!p))return W64_POINTER;if(n&&!se_ptr(c,p,n,slot==3))return c->error;if(done&&!se_wic_output64(c,done,4))return c->error;
  if(slot==4){const uint8_t*in=n?se_ptr(c,p,n,0):NULL;int hr=se_wic_stream_write64(c,s,o->object,in,n);if(hr||c->error)return hr;if(done)se_store(c,done,n,4);return 0;}
  uint64_t take=o->pos<o->size?o->size-o->pos:0;if(take>n)take=n;uint8_t*out=take?se_ptr(c,p,take,1):NULL;
  if(o->fd>=0){if(o->initialized==2)return UINT32_C(0x80030005);size_t got=0;while(got<take){ssize_t r=pread(o->fd,out+got,(size_t)take-got,(off_t)(o->pos+got));if(r<0&&errno==EINTR)continue;if(r<0)return UINT32_C(0x8003001e);if(!r)break;got+=(size_t)r;}take=got;
  }else if(take){const uint8_t*in=se_ptr(c,o->borrowed+o->pos,take,0);if(c->error)return c->error;memmove(out,in,(size_t)take);}
  o->pos+=take;if(done)se_store(c,done,take,4);return take==n?0:1;
 }
 if(slot==8){uint32_t flags=(uint32_t)se_winarg(c,1);if(c->error)return c->error;if(flags)return c->error=SE_TARGET;if(o->fd>=0&&o->initialized==2&&fsync(o->fd))return UINT32_C(0x8003001d);return 0;}
 if(slot==12){uint64_t out=se_winarg(c,1);uint32_t flags=(uint32_t)se_winarg(c,2);if(c->error)return c->error;if(!out)return W64_POINTER;if(!se_wic_output64(c,out,0x58))return c->error;if(flags!=1)return c->error=SE_TARGET;
  uint8_t*p=se_ptr(c,out,0x58,1);memset(p,0,0x58);se_store(c,out+8,2,4);se_store(c,out+16,o->size,8);se_store(c,out+48,o->initialized==2?1:o->initialized==3?2:0,4);return 0;
 }
 return c->error=SE_TARGET;
}
static inline int se_wic_source64(SeCpu*c,SeWic64*s,SeWicObject64*o,unsigned slot){
 if(o->kind==W64_CONVERTER&&slot==9){uint64_t from=se_winarg(c,1),to=se_winarg(c,2),out=se_winarg(c,3);if(c->error)return c->error;if(!from||!to||!out)return W64_INVALID;
  const uint8_t*a=se_ptr(c,from,16,0),*b=se_ptr(c,to,16,0);if(!se_wic_output64(c,out,4)||c->error)return c->error;
  /* Unknown formats may be Windows-supported: don't invent FALSE. */
  if(!se_wic_format64(a)||!se_wic_format64(b))return c->error=SE_TARGET;se_store(c,out,1,4);return 0;
 }
 if(o->kind==W64_CONVERTER&&slot==8){uint64_t src=se_winarg(c,1),fmt=se_winarg(c,2),pal=se_winarg(c,4);uint32_t dither=(uint32_t)se_winarg(c,3),type=(uint32_t)se_winarg(c,6);uint64_t alpha=se_winfloatbits(c,5,8);if(c->error)return c->error;
  if(o->initialized)return W64_STATE;if(!src||!fmt)return W64_INVALID;const uint8_t*g=se_ptr(c,fmt,16,0);if(c->error)return c->error;unsigned f=se_wic_format64(g);SeWicObject64*p=se_wic_find64(s,src);
  if(!f||!p||!se_wic_is_source64(p->kind)||pal||type||alpha||!(dither==0||dither==1||dither==8)||p->refs==UINT32_MAX)return c->error=SE_TARGET;
  if(!p->initialized)return W64_STATE;int hr=se_wic_clone64(&o->image,&p->image);if(hr)return hr;o->image.alpha=f==W64_RGBA||f==W64_BGRA;
  if(!o->image.alpha)for(size_t i=0;i<(size_t)o->image.width*o->image.height;++i)o->image.rgba[i*4+3]=255;
  se_wic_pin64(c,s,src);o->parent=src;o->format=f;o->initialized=1;o->dpi_x=p->dpi_x;o->dpi_y=p->dpi_y;return 0;
 }
 if(!o->initialized)return W64_STATE;
 if(slot==3||slot==5){uint64_t x=se_winarg(c,1),y=se_winarg(c,2);if(c->error)return c->error;if(!x||!y)return W64_INVALID;if(!se_wic_output64(c,x,slot==3?4:8)||!se_wic_output64(c,y,slot==3?4:8))return c->error;
  if(slot==3){se_store(c,x,o->image.width,4);se_store(c,y,o->image.height,4);}else{uint64_t a,b;memcpy(&a,&o->dpi_x,8);memcpy(&b,&o->dpi_y,8);se_store(c,x,a,8);se_store(c,y,b,8);}return 0;
 }
 if(slot==4){uint64_t out=se_winarg(c,1);if(c->error)return c->error;if(!out)return W64_INVALID;if(!se_wic_output64(c,out,16))return c->error;memcpy(se_ptr(c,out,16,1),se_wic_pixel_guid64(o->format),16);return 0;}
 if(slot==6)return W64_PALETTE;
 if(slot==7){uint64_t rect=se_winarg(c,1),out=se_winarg(c,4);uint32_t stride=(uint32_t)se_winarg(c,2),n=(uint32_t)se_winarg(c,3);if(c->error)return c->error;return se_wic_copy_pixels64(c,o,rect,stride,n,out);}
 return c->error=SE_TARGET;
}
static inline int se_wic_encoder64(SeCpu*c,SeWic64*s,SeWicObject64*o,unsigned slot){
 if(slot==3){uint64_t stream=se_winarg(c,1);uint32_t cache=(uint32_t)se_winarg(c,2);if(c->error)return c->error;if(o->initialized)return W64_STATE;if(!stream)return W64_INVALID;if(cache>2)return W64_INVALID;
  SeWicObject64*p=se_wic_find64(s,stream);SeIstreamHg64*i=se_istream_find64(s->streams,stream);
  if((!p&&!i)||(p&&(p->kind!=W64_STREAM||!p->initialized))||(p&&p->refs==UINT32_MAX)||(i&&i->refs==UINT32_MAX))return c->error=SE_TARGET;
  if(p&&p->initialized==1)return UINT32_C(0x80030005);if(se_wic_pin64(c,s,stream))return c->error;o->stream=stream;o->initialized=1;return 0;
 }
 if(slot==4){uint64_t out=se_winarg(c,1);if(c->error)return c->error;if(!out)return W64_INVALID;if(!se_wic_output64(c,out,16))return c->error;memcpy(se_ptr(c,out,16,1),o->container==SE_WIC_PNG64?se_wic_guid_png64:se_wic_guid_bmp64,16);return 0;}
 if(slot==5){uint64_t out=se_winarg(c,1);if(c->error)return c->error;if(!out)return W64_INVALID;if(!se_wic_output64(c,out,8))return c->error;SeWicObject64*p=se_wic_new64(c,s,W64_ENCODERINFO);if(!p)return c->error;p->container=o->container;se_store(c,out,p->object,8);return 0;}
 if(slot==10){uint64_t out=se_winarg(c,1),options=se_winarg(c,2);if(c->error)return c->error;if(!out)return W64_INVALID;if(!se_wic_output64(c,out,8)||(options&&!se_wic_output64(c,options,8)))return c->error;
  if(!o->initialized||o->committed||o->lines)return W64_STATE;if(o->refs==UINT32_MAX||se_wic_room64(c,s,options?2:1))return c->error=SE_TARGET;
  SeWicObject64*f=se_wic_new64(c,s,W64_ENCODEFRAME);f->container=o->container;f->parent=o->object;++o->refs;o->lines=1;se_store(c,out,f->object,8);
  if(options){SeWicObject64*b=se_wic_new64(c,s,W64_PROPERTY);b->container=o->container;se_store(c,options,b->object,8);}return 0;
 }
 if(slot==11){if(!o->initialized||o->committed)return W64_STATE;if(o->lines!=2)return W64_FRAME_MISSING;SeWicObject64*p=se_wic_find64(s,o->stream);if(p&&p->fd>=0&&fsync(p->fd))return UINT32_C(0x88982f71);o->committed=1;return 0;}
 return c->error=SE_TARGET;
}
static inline int se_wic_frame64(SeCpu*c,SeWic64*s,SeWicObject64*o,unsigned slot){
 if(slot==3){uint64_t options=se_winarg(c,1);if(c->error)return c->error;if(o->initialized)return W64_STATE;
  SeWicObject64*b=options?se_wic_find64(s,options):NULL;if(options&&(!b||b->kind!=W64_PROPERTY||b->container!=o->container))return c->error=SE_TARGET;o->v5=b?b->v5:0;o->initialized=1;return 0;
 }
 if(!o->initialized||o->committed)return W64_STATE;
 if(slot==4){uint32_t w=(uint32_t)se_winarg(c,1),h=(uint32_t)se_winarg(c,2);if(c->error)return c->error;if(!w||!h)return W64_INVALID;
  if(o->lines||o->image.rgba)return W64_STATE;if(w>16384||h>16384||(uint64_t)w*h*4>SE_WIC_IMAGE_LIMIT64)return c->error=SE_TARGET;o->image.width=w;o->image.height=h;return 0;
 }
 if(slot==5){uint64_t a=se_winfloatbits(c,1,8),b=se_winfloatbits(c,2,8);if(c->error)return c->error;double x,y;memcpy(&x,&a,8);memcpy(&y,&b,8);if(!isfinite(x)||!isfinite(y)||x<=0||y<=0)return W64_INVALID;
  if(x>1000000||y>1000000)return c->error=SE_TARGET;
  o->dpi_x=x;o->dpi_y=y;return 0;
 }
 if(slot==6){uint64_t fmt=se_winarg(c,1);if(c->error)return c->error;if(!fmt)return W64_INVALID;if(!se_wic_output64(c,fmt,16))return c->error;if(o->lines)return W64_STATE;
  const uint8_t*g=se_ptr(c,fmt,16,0);if(c->error)return c->error;unsigned requested=se_wic_format64(g);if(!requested)return c->error=SE_TARGET;
  unsigned selected=(requested==W64_BGRA&&(o->container==SE_WIC_PNG64||o->v5))?W64_BGRA:requested==W64_BGR?W64_BGR:
   (requested==W64_RGBA&&(o->container==SE_WIC_PNG64||o->v5))?W64_BGRA:W64_BGR;
  memcpy(se_ptr(c,fmt,16,1),se_wic_pixel_guid64(selected),16);o->format=selected;return 0;
 }
 if(slot==10){uint32_t lines=(uint32_t)se_winarg(c,1),stride=(uint32_t)se_winarg(c,2),n=(uint32_t)se_winarg(c,3);uint64_t p=se_winarg(c,4);if(c->error)return c->error;
  if(!o->format||!o->image.width||!o->image.height)return W64_STATE;if(lines>o->image.height-o->lines)return UINT32_C(0x88982f46);if(!lines)return W64_INVALID;
  SeWicImage64 part={0};int hr=se_wic_from_pixels64(c,&part,o->format,o->image.width,lines,stride,n,p);if(hr||c->error)return hr;
  if(!o->image.rgba){o->image.rgba=malloc((size_t)o->image.width*o->image.height*4);if(!o->image.rgba){se_wic_image_free64(&part);return W64_OOM;}}
  memcpy(o->image.rgba+(size_t)o->lines*o->image.width*4,part.rgba,(size_t)lines*o->image.width*4);se_wic_image_free64(&part);o->lines+=lines;o->image.alpha=o->format==W64_BGRA;return 0;
 }
 if(slot==12){if(o->lines!=o->image.height||!o->image.rgba)return UINT32_C(0x88982f8f);
  SeWicObject64*e=se_wic_find64(s,o->parent);if(!e||e->kind!=W64_ENCODER||!e->initialized||e->committed)return c->error=SE_TARGET;
  uint8_t*data=NULL;size_t n=0;SeWicImage64 view=o->image;view.dpi_x=o->dpi_x;view.dpi_y=o->dpi_y;int rc=se_wic_encode_native64(o->container,&view,&data,&n);int hr=se_wic_codec_hr64(c,rc);if(hr||c->error){free(data);return hr;}
  hr=se_wic_stream_write64(c,s,e->stream,data,n);free(data);if(hr||c->error)return hr;o->committed=1;e->lines=2;return 0;
 }
 return c->error=SE_TARGET;
}
static inline int se_wic_info64(SeCpu*c,SeWicObject64*o,unsigned slot){
 uint64_t out=se_winarg(c,1);if(c->error)return c->error;
 if(o->kind==W64_PIXELINFO&&(slot==3||slot==13||slot==14||slot==16||slot==17)){
  if(!out)return W64_INVALID;if(!se_wic_output64(c,out,4))return c->error;
  unsigned v=slot==3?32:slot==13?se_wic_bpp64(o->format)*8:slot==14?((o->format==W64_RGBA||o->format==W64_BGRA)?4:3):slot==16?(o->format==W64_RGBA||o->format==W64_BGRA):2;se_store(c,out,v,4);return 0;
 }
 if(o->kind==W64_PIXELINFO&&slot==11){if(!out)return W64_INVALID;if(!se_wic_output64(c,out,16))return c->error;memcpy(se_ptr(c,out,16,1),se_wic_pixel_guid64(o->format),16);return 0;}
 if(o->kind==W64_ENCODERINFO&&(slot==3||slot==21)){if(!out)return W64_INVALID;if(!se_wic_output64(c,out,4))return c->error;se_store(c,out,slot==3?2:0,4);return 0;}
 return c->error=SE_TARGET;
}
static inline int se_wic_property64(SeCpu*c,SeWicObject64*o,unsigned slot){
 if(slot!=4)return c->error=SE_TARGET;uint32_t count=(uint32_t)se_winarg(c,1);uint64_t props=se_winarg(c,2),values=se_winarg(c,3);if(c->error)return c->error;
 if(count!=1||o->container!=SE_WIC_BMP64)return c->error=SE_TARGET;
 if(!se_ptr(c,props,40,0)||!se_ptr(c,values,24,0))return c->error;uint64_t name=se_load(c,props+16,8);if(c->error)return c->error;
 static const char option[]="EnableV5Header32bppBGRA";
 for(unsigned i=0;i<sizeof option;++i){uint64_t ch=se_load(c,name+i*2,2);if(c->error)return c->error;if(ch!=(uint8_t)option[i])return c->error=SE_TARGET;}
 if(se_load(c,props,4)||se_load(c,props+4,2)||se_load(c,props+6,2)||se_load(c,props+8,4))return c->error?c->error:(c->error=SE_TARGET);
 if(se_load(c,values,2)!=11)return c->error?c->error:(c->error=SE_TARGET);uint16_t v=(uint16_t)se_load(c,values+8,2);if(c->error)return c->error;if(v!=0&&v!=65535)return c->error=SE_TARGET;o->v5=v!=0;return 0;
}
static inline int se_wic_dispatch64(SeCpu*c,SeWic64*s,uint64_t target){
 if(c->error)return c->error;if(!se_wic_is_thunk64(target)||(target-SE_WIC_THUNK64)%16)return c->error=SE_TARGET;
 uint64_t self=se_winarg(c,0);if(c->error)return c->error;SeWicObject64*o=se_wic_find64(s,self);if(!o)return c->error=SE_TARGET;
 unsigned method=(unsigned)((target-SE_WIC_THUNK64)/16),kind=method/W64_SLOTS,slot=method%W64_SLOTS;
 if(kind!=o->kind)return c->error=SE_TARGET;if(se_load(c,self,8)!=s->base+kind*256)return c->error?c->error:(c->error=SE_TARGET);if(!se_ptr(c,c->r[4],8,0))return c->error;
 if(slot==0){uint64_t iid=se_winarg(c,1),out=se_winarg(c,2);if(c->error)return c->error;if(!iid||!out)return se_crt_return(c,W64_POINTER);
  const uint8_t*g=se_ptr(c,iid,16,0);if(!se_wic_output64(c,out,8)||c->error)return c->error;
  int supported=se_wic_eq64(g,se_wic_guid_unknown64)||se_wic_eq64(g,se_wic_iid64(kind));
  if(kind==W64_PIXELINFO)supported|=se_wic_eq64(g,se_wic_guid_pixelinfo64)||se_wic_eq64(g,se_wic_guid_component64);
  if(kind==W64_ENCODERINFO)supported|=se_wic_eq64(g,se_wic_guid_component64);
  if(se_wic_is_source64(kind))supported|=se_wic_eq64(g,se_wic_guid_source64);
  if(kind==W64_STREAM)supported|=se_wic_eq64(g,se_wic_guid_istream64)||se_wic_eq64(g,se_wic_guid_sequential64);
  if(!supported){se_store(c,out,0,8);return se_crt_return(c,W64_NOINTERFACE);}if(o->refs==UINT32_MAX)return c->error=SE_TARGET;++o->refs;se_store(c,out,self,8);return se_crt_return(c,0);
 }
 if(slot==1){if(o->refs==UINT32_MAX)return c->error=SE_TARGET;return se_crt_return(c,++o->refs);}
 if(slot==2){uint32_t left=o->refs-1;se_wic_release64(c,s,self);return c->error?c->error:se_crt_return(c,left);}
 int hr;
 if(kind==W64_FACTORY)hr=se_wic_factory64(c,s,slot);
 else if(kind==W64_STREAM)hr=se_wic_stream64(c,s,o,slot);
 else if(se_wic_is_source64(kind))hr=se_wic_source64(c,s,o,slot);
 else if(kind==W64_ENCODER)hr=se_wic_encoder64(c,s,o,slot);
 else if(kind==W64_ENCODEFRAME)hr=se_wic_frame64(c,s,o,slot);
 else if(kind==W64_PIXELINFO||kind==W64_ENCODERINFO)hr=se_wic_info64(c,o,slot);
 else if(kind==W64_PROPERTY)hr=se_wic_property64(c,o,slot);
 else if(kind==W64_DECODER){
  if(slot==12){uint64_t out=se_winarg(c,1);if(c->error)return c->error;if(!out)hr=W64_INVALID;else if(!se_wic_output64(c,out,4))return c->error;else{se_store(c,out,1,4);hr=0;}}
  else if(slot==13){uint32_t index=(uint32_t)se_winarg(c,1);uint64_t out=se_winarg(c,2);if(c->error)return c->error;if(!out)hr=W64_INVALID;else if(!se_wic_output64(c,out,8))return c->error;else if(index){se_store(c,out,0,8);hr=UINT32_C(0x88982f05);}else{
   if(se_wic_room64(c,s,1))return c->error;SeWicImage64 image={0};hr=se_wic_clone64(&image,&o->image);if(!hr){SeWicObject64*f=se_wic_new64(c,s,W64_DECODEFRAME);f->image=image;f->dpi_x=image.dpi_x;f->dpi_y=image.dpi_y;f->initialized=1;f->format=image.alpha?W64_BGRA:W64_BGR;se_store(c,out,f->object,8);}}}
  else if(slot==5){uint64_t out=se_winarg(c,1);if(c->error)return c->error;if(!out)hr=W64_INVALID;else if(!se_wic_output64(c,out,16))return c->error;else{memcpy(se_ptr(c,out,16,1),o->container==SE_WIC_PNG64?se_wic_guid_png64:se_wic_guid_bmp64,16);hr=0;}}
  else return c->error=SE_TARGET;
 }else return c->error=SE_TARGET;
 return c->error?c->error:se_crt_return(c,(uint32_t)hr);
}
#endif
