#include "wic_native64.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <zlib.h>
static uint32_t rdbe(const uint8_t*p){return(uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
static uint32_t rdle(const uint8_t*p){return(uint32_t)p[3]<<24|(uint32_t)p[2]<<16|(uint32_t)p[1]<<8|p[0];}
static unsigned rd16(const uint8_t*p){return(unsigned)p[0]|(unsigned)p[1]<<8;}
static void wrbe(uint8_t*p,uint32_t v){p[0]=v>>24;p[1]=v>>16;p[2]=v>>8;p[3]=v;}
static void wrle(uint8_t*p,uint32_t v){p[3]=v>>24;p[2]=v>>16;p[1]=v>>8;p[0]=v;}
static int dims(uint32_t w,uint32_t h){return w&&h&&w<=16384&&h<=16384&&(uint64_t)w*h*4<=SE_WIC_IMAGE_LIMIT64;}
void se_wic_image_free64(SeWicImage64*i){if(i){free(i->rgba);memset(i,0,sizeof*i);}}
static unsigned paeth(unsigned a,unsigned b,unsigned c){int p=(int)a+(int)b-(int)c;int pa=abs(p-(int)a),pb=abs(p-(int)b),pc=abs(p-(int)c);return pa<=pb&&pa<=pc?a:pb<=pc?b:c;}
static int png_decode(const uint8_t*p,size_t n,SeWicImage64*out){
 uint32_t w=0,h=0;unsigned channels=0;size_t at=8,zlen=0;uint8_t*z=NULL,*raw=NULL,*rgba=NULL;int rc=SE_WIC_CODEC_BAD64,seen=0,ended=0,after=0;double dpi_x=96,dpi_y=96;
 while(at<=n&&n-at>=12){uint32_t len=rdbe(p+at);const uint8_t*t=p+at+4,*v=p+at+8;
  if(len>n-at-12)goto done;
  uLong crc=crc32(0,t,4);crc=crc32(crc,v,len);if((uint32_t)crc!=rdbe(v+len))goto done;
  if(!seen&&memcmp(t,"IHDR",4))goto done;
  if(!memcmp(t,"IHDR",4)){
   if(seen||len!=13)goto done;seen=1;w=rdbe(v);h=rdbe(v+4);
   if(!dims(w,h)){rc=SE_WIC_CODEC_PROFILE64;goto done;}
   if(v[8]!=8||(v[9]!=2&&v[9]!=6)||v[10]||v[11]||v[12]){rc=SE_WIC_CODEC_PROFILE64;goto done;}channels=v[9]==6?4:3;
  }else if(!memcmp(t,"IDAT",4)){
   if(after||!seen)goto done;seen=2;if(len>SE_WIC_FILE_LIMIT64-zlen){rc=SE_WIC_CODEC_PROFILE64;goto done;}
   uint8_t*q=realloc(z,zlen+len?zlen+len:1);if(!q){rc=SE_WIC_CODEC_OOM64;goto done;}z=q;memcpy(z+zlen,v,len);zlen+=len;
  }else if(!memcmp(t,"pHYs",4)){if(len!=9)goto done;if(v[8]==1){dpi_x=rdbe(v)*0.0254;dpi_y=rdbe(v+4)*0.0254;}else if(v[8])goto done;
  }else if(!memcmp(t,"IEND",4)){if(len||seen!=2)goto done;ended=1;at+=12;break;
  }else{
   if(seen==2)after=1;
   /* tRNS changes pixel semantics; PLTE for truecolour is advisory. Colour
    * management/gamma chunks are not applied, matching an unmanaged profile. */
   if(!memcmp(t,"tRNS",4)){rc=SE_WIC_CODEC_PROFILE64;goto done;}
   if(!(t[0]&32)&&memcmp(t,"PLTE",4)){rc=SE_WIC_CODEC_PROFILE64;goto done;}
  }
  at+=(size_t)len+12;
 }
 if(!ended||at!=n||!channels||!zlen)goto done;
 size_t row=(size_t)w*channels,rawlen=(row+1)*h;
 raw=malloc(rawlen);rgba=malloc((size_t)w*h*4);if(!raw||!rgba){rc=SE_WIC_CODEC_OOM64;goto done;}
 z_stream zs;memset(&zs,0,sizeof zs);zs.next_in=z;zs.avail_in=(uInt)zlen;zs.next_out=raw;zs.avail_out=(uInt)rawlen;
 if(inflateInit(&zs)!=Z_OK){rc=SE_WIC_CODEC_OOM64;goto done;}
 int zr=inflate(&zs,Z_FINISH);int exact=zr==Z_STREAM_END&&zs.total_out==rawlen&&zs.total_in==zlen;inflateEnd(&zs);if(!exact)goto done;
 for(uint32_t y=0;y<h;++y){uint8_t*r=raw+(row+1)*y+1,*prior=y?r-(row+1):NULL;unsigned filter=r[-1];if(filter>4)goto done;
  for(size_t x=0;x<row;++x){unsigned a=x>=channels?r[x-channels]:0,b=prior?prior[x]:0,c=prior&&x>=channels?prior[x-channels]:0;
   unsigned pred=filter==1?a:filter==2?b:filter==3?(a+b)/2:filter==4?paeth(a,b,c):0;r[x]=(uint8_t)(r[x]+pred);}
  for(uint32_t x=0;x<w;++x){uint8_t*d=rgba+((size_t)y*w+x)*4;memcpy(d,r+(size_t)x*channels,3);d[3]=channels==4?r[(size_t)x*channels+3]:255;}
 }
 *out=(SeWicImage64){w,h,channels==4,rgba,dpi_x,dpi_y};rgba=NULL;rc=0;
 done:free(z);free(raw);free(rgba);return rc;
}
static int bmp_decode(const uint8_t*p,size_t n,SeWicImage64*out){
 if(n<18)return SE_WIC_CODEC_BAD64;uint32_t dib=rdle(p+14);if(dib==12||dib==16||dib==64||dib==108)return SE_WIC_CODEC_PROFILE64;if(n<54)return SE_WIC_CODEC_BAD64;uint32_t off=rdle(p+10),hdr=rdle(p+14),w=rdle(p+18),hu=rdle(p+22),comp=rdle(p+30);int32_t sh;memcpy(&sh,&hu,4);
 if(hdr<40||hdr>n-14||off<14u+hdr||off>n||rd16(p+26)!=1)return SE_WIC_CODEC_BAD64;
 if(!sh||sh==INT32_MIN)return SE_WIC_CODEC_BAD64;uint32_t h=sh<0?(uint32_t)-sh:(uint32_t)sh;unsigned bits=rd16(p+28),alpha=0;
 if(!dims(w,h))return SE_WIC_CODEC_PROFILE64;
 if(bits!=24&&bits!=32)return SE_WIC_CODEC_PROFILE64;
 if(comp==3){if(bits!=32||hdr!=124)return SE_WIC_CODEC_PROFILE64;
  if(rdle(p+54)!=0x00ff0000||rdle(p+58)!=0x0000ff00||rdle(p+62)!=0x000000ff||rdle(p+66)!=0xff000000)return SE_WIC_CODEC_PROFILE64;alpha=1;
 }else if(comp)return SE_WIC_CODEC_PROFILE64;
 size_t row=((size_t)w*(bits/8)+3)&~(size_t)3;
 if((uint64_t)row*h>n-off)return SE_WIC_CODEC_BAD64;
 uint8_t*rgba=malloc((size_t)w*h*4);if(!rgba)return SE_WIC_CODEC_OOM64;
 for(uint32_t y=0;y<h;++y){const uint8_t*r=p+off+row*(sh<0?y:h-y-1);
  for(uint32_t x=0;x<w;++x){uint8_t*d=rgba+((size_t)y*w+x)*4;const uint8_t*s=r+(size_t)x*(bits/8);d[0]=s[2];d[1]=s[1];d[2]=s[0];d[3]=alpha?s[3]:255;}}
 *out=(SeWicImage64){w,h,alpha,rgba,rdle(p+38)?rdle(p+38)*0.0254:96,rdle(p+42)?rdle(p+42)*0.0254:96};return 0;
}
int se_wic_decode_native64(const uint8_t*p,size_t n,SeWicImage64*out,unsigned*container){
 if(!out||!container||(!p&&n))return SE_WIC_CODEC_BAD64;memset(out,0,sizeof*out);*container=0;
 if(n>SE_WIC_FILE_LIMIT64)return SE_WIC_CODEC_PROFILE64;
 static const uint8_t sig[8]={137,80,78,71,13,10,26,10};
 if(n>=8&&!memcmp(p,sig,8)){*container=SE_WIC_PNG64;return png_decode(p,n,out);}
 if(n>=2&&p[0]=='B'&&p[1]=='M'){*container=SE_WIC_BMP64;return bmp_decode(p,n,out);}
 /* Known WIC formats outside our declared codec subset. */
 if((n>=2&&p[0]==255&&p[1]==216)||(n>=3&&!memcmp(p,"GIF",3))||(n>=2&&((p[0]=='I'&&p[1]=='I')||(p[0]=='M'&&p[1]=='M'))))return SE_WIC_CODEC_PROFILE64;
 return SE_WIC_CODEC_BAD64;
}
static void chunk(uint8_t*p,const char*t,const uint8_t*v,uint32_t n){wrbe(p,n);memcpy(p+4,t,4);if(n)memcpy(p+8,v,n);uLong crc=crc32(0,p+4,4);crc=crc32(crc,p+8,n);wrbe(p+8+n,(uint32_t)crc);}
int se_wic_encode_native64(unsigned kind,const SeWicImage64*i,uint8_t**out,size_t*len){
 if(!out||!len||!i||!i->rgba)return SE_WIC_CODEC_BAD64;*out=NULL;*len=0;
 if(!dims(i->width,i->height))return SE_WIC_CODEC_PROFILE64;
 uint32_t w=i->width,h=i->height;unsigned channels=i->alpha?4:3;
 double dx=i->dpi_x>0?i->dpi_x:96,dy=i->dpi_y>0?i->dpi_y:96;if(!(dx<=1000000&&dy<=1000000))return SE_WIC_CODEC_PROFILE64;uint32_t ppmx=(uint32_t)(dx/0.0254+0.5),ppmy=(uint32_t)(dy/0.0254+0.5);
 if(kind==SE_WIC_BMP64){size_t row=((size_t)w*channels+3)&~(size_t)3;size_t off=i->alpha?138:54,n=off+row*h;uint8_t*p=calloc(1,n);if(!p)return SE_WIC_CODEC_OOM64;
  p[0]='B';p[1]='M';wrle(p+2,(uint32_t)n);wrle(p+10,(uint32_t)off);wrle(p+14,i->alpha?124:40);wrle(p+18,w);wrle(p+22,h);p[26]=1;p[28]=channels*8;wrle(p+30,i->alpha?3:0);wrle(p+34,(uint32_t)(row*h));
  wrle(p+38,ppmx);wrle(p+42,ppmy);
  if(i->alpha){wrle(p+54,0x00ff0000);wrle(p+58,0x0000ff00);wrle(p+62,0x000000ff);wrle(p+66,0xff000000);wrle(p+70,0x73524742);wrle(p+122,4);}
  for(uint32_t y=0;y<h;++y)for(uint32_t x=0;x<w;++x){uint8_t*d=p+off+row*(h-y-1)+(size_t)x*channels;const uint8_t*s=i->rgba+((size_t)y*w+x)*4;d[0]=s[2];d[1]=s[1];d[2]=s[0];if(i->alpha)d[3]=s[3];}
  *out=p;*len=n;return 0;
 }
 if(kind!=SE_WIC_PNG64)return SE_WIC_CODEC_PROFILE64;
 size_t row=(size_t)w*channels,rawlen=(row+1)*h;uint8_t*raw=malloc(rawlen);uLongf zn=compressBound((uLong)rawlen);uint8_t*z=malloc(zn);
 if(!raw||!z){free(raw);free(z);return SE_WIC_CODEC_OOM64;}
 for(uint32_t y=0;y<h;++y){uint8_t*r=raw+(row+1)*y;r[0]=0;for(uint32_t x=0;x<w;++x)memcpy(r+1+(size_t)x*channels,i->rgba+((size_t)y*w+x)*4,channels);}
 int zr=compress2(z,&zn,raw,(uLong)rawlen,Z_DEFAULT_COMPRESSION);free(raw);if(zr!=Z_OK){free(z);return zr==Z_MEM_ERROR?SE_WIC_CODEC_OOM64:SE_WIC_CODEC_BAD64;}
 size_t n=8+25+21+12+(size_t)zn+12;uint8_t*p=malloc(n);if(!p){free(z);return SE_WIC_CODEC_OOM64;}
 static const uint8_t sig[8]={137,80,78,71,13,10,26,10};memcpy(p,sig,8);uint8_t ih[13]={0};wrbe(ih,w);wrbe(ih+4,h);ih[8]=8;ih[9]=i->alpha?6:2;chunk(p+8,"IHDR",ih,13);uint8_t phys[9];wrbe(phys,ppmx);wrbe(phys+4,ppmy);phys[8]=1;chunk(p+33,"pHYs",phys,9);chunk(p+54,"IDAT",z,(uint32_t)zn);chunk(p+66+zn,"IEND",NULL,0);free(z);*out=p;*len=n;return 0;
}
