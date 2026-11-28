#pragma once
/* Opt-in, diagnostic-only D3D11 frame capture. No allocation or native calls
 * occur unless SE64_D3D11_CAPTURE_FRAME selects the current Present frame. */
#include <d3d11.h>
#include <dxgi.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
#include <iterator>
#include <cmath>
#include <limits>
#include <map>
#include <set>

namespace se64_frame_capture {
static const GUID shader_blob_guid={0x5e64a641,0x9fb2,0x4df8,{0x91,0x5a,0x64,0x63,0x61,0x70,0x74,0x31}};
/* R21 se64-opus-render1 (se64.rendiag): DXBC sha256 hex (64 bytes) kept instead of the whole blob. */
static const GUID shader_hash_guid={0x5e64a643,0x9fb2,0x4df8,{0x91,0x5a,0x64,0x63,0x61,0x70,0x74,0x31}};
static const GUID layout_blob_guid={0x5e64a642,0x9fb2,0x4df8,{0x91,0x5a,0x64,0x63,0x61,0x70,0x74,0x31}};
inline std::string json_string(const char*p){
 std::string s="\"";static const char hex[]="0123456789abcdef";
 for(;*p;++p){unsigned char x=(unsigned char)*p;if(x=='"'||x=='\\'){s+='\\';s+=(char)x;}else if(x<32||x>=127){s+="\\u00";s+=hex[x>>4];s+=hex[x&15];}else s+=(char)x;}return s+'"';
}
/* Private diagnostic metadata contains values and copied semantic strings,
 * never process pointers. A failed attachment changes no guest API result. */
inline void remember_layout(ID3D11InputLayout*layout,const D3D11_INPUT_ELEMENT_DESC*elements,unsigned count){
 if(!layout||count>32)return;std::string s="[";
 for(unsigned i=0;i<count;++i){const auto&e=elements[i];char tail[256];
  std::snprintf(tail,sizeof tail,",\"semantic_index\":%u,\"format\":%u,\"input_slot\":%u,\"aligned_byte_offset\":%u,\"input_class\":%u,\"instance_step_rate\":%u}",e.SemanticIndex,(unsigned)e.Format,e.InputSlot,e.AlignedByteOffset,(unsigned)e.InputSlotClass,e.InstanceDataStepRate);
  if(i)s+=',';s+="{\"semantic\":";s+=json_string(e.SemanticName?e.SemanticName:"");s+=tail;
 }s+=']';layout->SetPrivateData(layout_blob_guid,(UINT)s.size(),s.data());
}
inline std::string layout_json(ID3D11InputLayout*layout){
 if(!layout)return {};UINT n=0;if(FAILED(layout->GetPrivateData(layout_blob_guid,&n,nullptr))||!n||n>32768)return {};
 std::string s(n,'\0');if(FAILED(layout->GetPrivateData(layout_blob_guid,&n,s.data()))||n!=s.size())return {};return s;
}
/* R21 se64-opus-firecolor3 (se64.rendiag only): once, the provider's CheckFormatSupport for the
 * formats that differ between D3D11 and Vulkan component order (IA_VERTEX_BUFFER = 0x200 says if
 * VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT exists, e.g. B8G8R8A8_UNORM vertex colours on Adreno), then every
 * DISTINCT input layout (semantic/format list), appended to <rundir>/rendiag-layouts.txt + stderr.
 * Native queries only; no guest-visible change. */
struct LayoutNotes{bool formats=false;std::vector<std::string> seen;};
inline LayoutNotes&layout_notes(){static LayoutNotes n;return n;}
inline void rendiag_layout_note(const std::string&base,ID3D11Device*dev,ID3D11InputLayout*layout,const std::string&json){
 LayoutNotes&n=layout_notes();FILE*f=std::fopen((base+"rendiag-layouts.txt").c_str(),"a");
 if(!n.formats){n.formats=true;static const unsigned ids[]={87,88,91,93,90,28,29,27,85,86,115,71,72,74,75,77,78,80,83,98,99,24,26,10,2,6,16,34,35,49,61,65};
  std::string line="se64_rendiag format_support";for(unsigned id:ids){UINT sup=0;HRESULT hr=dev->CheckFormatSupport((DXGI_FORMAT)id,&sup);char b[48];std::snprintf(b,sizeof b," %u:%08x%s",id,(unsigned)sup,FAILED(hr)?"!":"");line+=b;}
  line+="  (0x200=IA_VERTEX_BUFFER 0x20=TEXTURE2D 0x100=SHADER_SAMPLE)";std::fprintf(stderr,"%s\n",line.c_str());if(f)std::fprintf(f,"%s\n",line.c_str());}
 if(json.empty()||n.seen.size()>=4096){if(f)std::fclose(f);return;}
 for(const auto&x:n.seen)if(x==json){if(f)std::fclose(f);return;}
 n.seen.push_back(json);if(f){std::fprintf(f,"layout %zu %p %s\n",n.seen.size(),(void*)layout,json.c_str());std::fclose(f);}
 if(json.find("\"format\":87,")!=std::string::npos||json.find("\"format\":88,")!=std::string::npos)std::fprintf(stderr,"se64_rendiag bgra_vertex_layout %p %s\n",(void*)layout,json.c_str());
}
inline std::string sha256(const uint8_t*data,size_t size){static const uint32_t k[64]={0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};uint32_t h[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};uint64_t bits=(uint64_t)size*8;size_t total=((size+9+63)/64)*64;std::vector<uint8_t>b(total);if(size)std::memcpy(b.data(),data,size);b[size]=0x80;for(unsigned i=0;i<8;++i)b[total-1-i]=(uint8_t)(bits>>(8*i));auto rotr=[](uint32_t x,unsigned n){return (x>>n)|(x<<(32-n));};for(size_t off=0;off<total;off+=64){uint32_t w[64];for(unsigned i=0;i<16;++i)w[i]=(uint32_t)b[off+i*4]<<24|(uint32_t)b[off+i*4+1]<<16|(uint32_t)b[off+i*4+2]<<8|b[off+i*4+3];for(unsigned i=16;i<64;++i){uint32_t a=rotr(w[i-15],7)^rotr(w[i-15],18)^(w[i-15]>>3),z=rotr(w[i-2],17)^rotr(w[i-2],19)^(w[i-2]>>10);w[i]=w[i-16]+a+w[i-7]+z;}uint32_t a=h[0],c=h[2],b0=h[1],d=h[3],e=h[4],f=h[5],g=h[6],q=h[7];for(unsigned i=0;i<64;++i){uint32_t s1=rotr(e,6)^rotr(e,11)^rotr(e,25),ch=(e&f)^(~e&g),t1=q+s1+ch+k[i]+w[i],s0=rotr(a,2)^rotr(a,13)^rotr(a,22),maj=(a&b0)^(a&c)^(b0&c),t2=s0+maj;q=g;g=f;f=e;e=d+t1;d=c;c=b0;b0=a;a=t1+t2;}h[0]+=a;h[1]+=b0;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=q;}char out[65];for(unsigned i=0;i<8;++i)std::snprintf(out+i*8,9,"%08x",h[i]);return out;}
inline std::string shader_sha(ID3D11DeviceChild*s){if(!s)return {};UINT n=0;if(FAILED(s->GetPrivateData(shader_blob_guid,&n,nullptr))||!n||n>(1u<<20))return {};std::vector<uint8_t>b(n);if(FAILED(s->GetPrivateData(shader_blob_guid,&n,b.data())))return {};return sha256(b.data(),n);}
struct __attribute__((visibility("hidden"))) State {
  uint64_t requested=0, frame=1, draw=0;
  bool geometry=false;
  std::string dir;
  std::vector<std::string> calls;
  std::set<std::string> saved_buffers;
  /* R21 se64-opus-render1: run-dir switch se64.rendiag (device has no SE64_D3D11_CAPTURE_DIR/
   * SE64_PRIVATE_CAPTURE_REQUEST). Absent file = retain stays false and every path below is the
   * pre-render1 code. Armed at bridge construction: shader DXBC sha256 retained per shader; the
   * trigger file <rundir>/se64.rendiaggo ("<span> <images>", both optional, default "1 0") is
   * polled every 16 Presents and each NEW mtime captures the next Present span into
   * <rundir>/rendiag-<pid>-<frame>/ (draw-*.json + present.json, images only if <images>=1; with <lo> <hi> given, images only for those draws). */
  bool retain=false,images=true;unsigned dump_lo=0,dump_hi=0;bool go_geometry=false;std::set<std::string> saved_textures; /* R21 firecolor3: go-file fields 3..5 */
  std::string dump_ps; /* dsdiag: optional go-file field 6 = PS DXBC sha256 hex prefix; images/raw dumps/geometry of lo..hi only for draws whose PS hash starts with it (draw indices shift by +-100 between frames) */
  unsigned span_override=0;std::string rd_base;long long go_stamp=-1;uint64_t poll_tick=0;
  static std::string rendiag_run_dir(){static const char*const names[2]={"SE64_LIVECTL_FILE","SE64_LIVECTL_FILE_ALT"};for(const char*nm:names){const char*p=std::getenv(nm);size_t n=p?std::strlen(p):0;if(n<8||n>480||std::strcmp(p+n-8,"se64.ctl"))continue;std::string d(p,n-8);if(!::access((d+"se64.rendiag").c_str(),R_OK))return d;}const char*e=std::getenv("SE64_D3D11_RENDIAG_DIR");if(e&&*e&&std::strlen(e)<400){std::string d(e);if(d.back()!='/')d+='/';return d;}return {};}
  void poll_rendiag(){if(!retain||(++poll_tick&15u))return;struct stat st{};std::string go=rd_base+"se64.rendiaggo";if(::stat(go.c_str(),&st))return;long long stamp=(long long)st.st_mtime*1000000000LL+(long long)st.st_mtim.tv_nsec;if(stamp==go_stamp)return;go_stamp=stamp;
   unsigned sp=1,im=0,lo=0,hi=0,ge=0;std::string dps;FILE*f=std::fopen(go.c_str(),"r");if(f){if(std::fscanf(f,"%u",&sp)==1){if(std::fscanf(f,"%u",&im)!=1)im=0;else if(std::fscanf(f,"%u %u",&lo,&hi)!=2)lo=hi=0;else if(std::fscanf(f,"%u",&ge)!=1)ge=0;else{char psb[65]={0};if(std::fscanf(f,"%64s",psb)==1)dps=psb;}}std::fclose(f);}if(!sp||sp>8)sp=1;if(!lo||hi<lo)lo=hi=0;
   char d[512];std::snprintf(d,sizeof(d),"%srendiag-%ld-%llu",rd_base.c_str(),(long)getpid(),(unsigned long long)(frame+1));::umask(022);if(::mkdir(d,0755)&&errno!=EEXIST)return; /* root: shell-readable on Android 15 obb (run-as has no obb access) */
   requested=frame+1;span_override=sp;images=im!=0;dump_lo=lo;dump_hi=hi;go_geometry=ge!=0;dump_ps=dps;draw=0;calls.clear();saved_buffers.clear();saved_textures.clear();dir=d;std::fprintf(stderr,"se64_rendiag capture frame=%llu span=%u images=%u dump=%u..%u geometry=%u ps=%s dir=%s\n",(unsigned long long)requested,sp,im,lo,hi,ge,dps.c_str(),d);}
  void note_unmap(const void*resource,unsigned role,const uint8_t*data,uint64_t bytes){if(!active())return;uint64_t h=1469598103934665603ULL,z=0;if(data)for(uint64_t i=0;i<bytes;++i){h=(h^data[i])*1099511628211ULL;z+=!data[i];}char b[256];std::snprintf(b,sizeof(b),"{\"unmap\":\"%p\",\"role\":%u,\"bytes\":%llu,\"fnv1a64\":\"%016llx\",\"zero_bytes\":%llu}",resource,role,(unsigned long long)bytes,(unsigned long long)h,(unsigned long long)z);calls.emplace_back(b);}
  State(){const char *e=std::getenv("SE64_D3D11_CAPTURE_FRAME");if(e&&*e){char *end=nullptr;unsigned long long n=std::strtoull(e,&end,10);if(end&&!*end&&n)requested=n;}
    if(requested){const char*g=std::getenv("SE64_D3D11_CAPTURE_GEOMETRY");geometry=g&&std::strcmp(g,"1")==0;char p[160];{const char*base=std::getenv("SE64_D3D11_CAPTURE_DIR");std::snprintf(p,sizeof(p),"%s/se64-d3d11-framecap-%ld-%llu",base&&*base?base:"/tmp",(long)getpid(),(unsigned long long)requested);}dir=p;if(::mkdir(dir.c_str(),0700)&&errno!=EEXIST){requested=0;geometry=false;dir.clear();}}
    if(!requested){rd_base=rendiag_run_dir();if(!rd_base.empty()){retain=true;std::fprintf(stderr,"se64_rendiag armed=1 base=%s trigger=se64.rendiaggo\n",rd_base.c_str());}}}
  /* Opt-in capture-on-demand: an external marker file (SE64_PRIVATE_CAPTURE_REQUEST)
   * carrying a future Present number arms the capture without restarting the guest.
   * SE64_PRIVATE_CAPTURE_SPAN (default 1) widens the active window to that many
   * Present intervals, so render pipelines that split one game frame across two
   * Presents can be captured whole (the world pass plus the post chain). */
  void poll_request(){if(retain){poll_rendiag();return;}const char*p=std::getenv("SE64_PRIVATE_CAPTURE_REQUEST");if(!p)return;FILE*f=std::fopen(p,"r");unsigned long long n=0;if(f){int ok=std::fscanf(f,"%llu",&n);std::fclose(f);if(ok==1&&n>frame&&n!=requested){requested=n;draw=0;calls.clear();char d[512];const char*base=std::getenv("SE64_D3D11_CAPTURE_DIR");std::snprintf(d,sizeof(d),"%s/capture-%llu",base&&*base?base:"/owned",(unsigned long long)n);if(::mkdir(d,0700)&&errno!=EEXIST){requested=0;dir.clear();}else dir=d;}}}
  __attribute__((noinline,cold)) unsigned span()const{if(span_override)return span_override;static unsigned v=[](){const char*s=std::getenv("SE64_PRIVATE_CAPTURE_SPAN");return s&&*s?(unsigned)std::strtoul(s,nullptr,10):1u;}();return v?v:1u;}
  inline __attribute__((always_inline)) bool active()const{if(__builtin_expect(!requested,1))return false;return frame>=requested&&frame<requested+span();}
  void note(unsigned slot,const uint64_t *args,unsigned count){if(!active())return;char b[512];int n=std::snprintf(b,sizeof(b),"{\"slot\":%u,\"args\":[",slot);for(unsigned i=0;i<count&&n>0&&n<(int)sizeof(b)-32;++i)n+=std::snprintf(b+n,sizeof(b)-n,"%s\"0x%llx\"",i?",":"",(unsigned long long)args[i]);if(n>0&&n<(int)sizeof(b)-4){std::snprintf(b+n,sizeof(b)-n,"]}");calls.emplace_back(b);}}
};
inline void rendiag_layout_note(State&s,ID3D11Device*d,ID3D11InputLayout*l){if(s.retain&&d&&l)rendiag_layout_note(s.rd_base,d,l,layout_json(l));}
inline uint32_t crc32(const uint8_t*p,size_t n){uint32_t c=~0u;for(size_t i=0;i<n;++i){c^=p[i];for(int k=0;k<8;++k)c=(c>>1)^(0xedb88320u&-(c&1));}return ~c;}
inline void be32(std::vector<uint8_t>&v,uint32_t x){v.push_back(x>>24);v.push_back(x>>16);v.push_back(x>>8);v.push_back(x);}
inline void chunk(std::vector<uint8_t>&p,const char*t,const uint8_t*d,size_t n){be32(p,(uint32_t)n);size_t s=p.size();p.insert(p.end(),t,t+4);if(n)p.insert(p.end(),d,d+n);be32(p,crc32(p.data()+s,p.size()-s));}
inline bool png(const std::string&path,unsigned w,unsigned h,unsigned channels,const uint8_t*src,size_t pitch){if(!w||!h||channels<1||channels>4||w>8192||h>8192)return false;
 std::vector<uint8_t> raw;raw.reserve((size_t)(w*channels+1)*h);for(unsigned y=0;y<h;++y){raw.push_back(0);raw.insert(raw.end(),src+(size_t)y*pitch,src+(size_t)y*pitch+(size_t)w*channels);}
 std::vector<uint8_t> z={0x78,0x01};size_t at=0;while(at<raw.size()){unsigned n=(unsigned)std::min<size_t>(65535,raw.size()-at);bool last=at+n==raw.size();z.push_back(last?1:0);z.push_back(n);z.push_back(n>>8);unsigned inv=(~n)&65535;z.push_back(inv);z.push_back(inv>>8);z.insert(z.end(),raw.begin()+at,raw.begin()+at+n);at+=n;}
 uint32_t a=1,b=0;for(uint8_t x:raw){a=(a+x)%65521;b=(b+a)%65521;}be32(z,(b<<16)|a);
 std::vector<uint8_t> out={137,80,78,71,13,10,26,10},ih;be32(ih,w);be32(ih,h);ih.push_back(8);ih.push_back(channels==1?0:channels==2?4:channels==3?2:6);ih.insert(ih.end(),{0,0,0});chunk(out,"IHDR",ih.data(),ih.size());chunk(out,"IDAT",z.data(),z.size());chunk(out,"IEND",nullptr,0);
 FILE*f=std::fopen(path.c_str(),"wb");if(!f)return false;bool ok=std::fwrite(out.data(),1,out.size(),f)==out.size();std::fclose(f);return ok;}
inline const char*fmt(DXGI_FORMAT f){switch(f){
#define FMT(x) case DXGI_FORMAT_##x:return #x
FMT(UNKNOWN);FMT(R16_UINT);FMT(R32_UINT);FMT(R8G8B8A8_UINT);FMT(R32G32B32A32_FLOAT);FMT(R32G32B32_FLOAT);FMT(R32G32_FLOAT);FMT(R8G8B8A8_UNORM);FMT(R8G8B8A8_UNORM_SRGB);FMT(B8G8R8A8_UNORM);FMT(B8G8R8A8_UNORM_SRGB);FMT(R16G16B16A16_FLOAT);FMT(R11G11B10_FLOAT);FMT(R10G10B10A2_UNORM);FMT(R16G16_FLOAT);FMT(R8G8_UNORM);FMT(R8_UNORM);FMT(R16_UNORM);FMT(R32_FLOAT);FMT(R16_FLOAT);FMT(D16_UNORM);FMT(D24_UNORM_S8_UINT);FMT(D32_FLOAT);FMT(D32_FLOAT_S8X24_UINT);FMT(R16_TYPELESS);FMT(R24G8_TYPELESS);FMT(R32_TYPELESS);FMT(R32G8X24_TYPELESS);FMT(R24_UNORM_X8_TYPELESS);FMT(R32_FLOAT_X8X24_TYPELESS);FMT(R16G16_TYPELESS);FMT(R16G16B16A16_TYPELESS);FMT(R8G8_TYPELESS);FMT(R8_TYPELESS);
/* R21 firecolor3: name the texture families of effect/palette textures (was "other"). */
FMT(BC1_TYPELESS);FMT(BC1_UNORM);FMT(BC1_UNORM_SRGB);FMT(BC2_TYPELESS);FMT(BC2_UNORM);FMT(BC2_UNORM_SRGB);FMT(BC3_TYPELESS);FMT(BC3_UNORM);FMT(BC3_UNORM_SRGB);FMT(BC4_UNORM);FMT(BC4_SNORM);FMT(BC5_UNORM);FMT(BC5_SNORM);FMT(BC6H_UF16);FMT(BC6H_SF16);FMT(BC7_TYPELESS);FMT(BC7_UNORM);FMT(BC7_UNORM_SRGB);FMT(B8G8R8X8_UNORM);FMT(B8G8R8X8_UNORM_SRGB);FMT(B5G6R5_UNORM);FMT(B5G5R5A1_UNORM);FMT(B4G4R4A4_UNORM);FMT(A8_UNORM);FMT(R8G8B8A8_TYPELESS);FMT(B8G8R8A8_TYPELESS);FMT(R8G8B8A8_SNORM);FMT(R16G16B16A16_UNORM);FMT(R16G16_UNORM);FMT(R9G9B9E5_SHAREDEXP);
#undef FMT
default:return "other";}}
inline float uf11(uint32_t v,unsigned mant){unsigned e=(v>>mant)&31,m=v&((1u<<mant)-1);if(e==0)return std::ldexp((float)m, -14-(int)mant);if(e==31)return m?NAN:INFINITY;return std::ldexp(1.0f+(float)m/(1u<<mant),(int)e-15);}
inline float half(uint16_t h){unsigned e=(h>>10)&31,m=h&1023;float v=e==0?std::ldexp((float)m,-24):e==31?(m?NAN:INFINITY):std::ldexp(1.0f+(float)m/1024.0f,(int)e-15);return (h&0x8000)?-v:v;}
struct ViewImage {unsigned width=0,height=0,channels=0;double minimum=0,maximum=0;bool ok=false;};
/* Decode the typed view format, never guess a type from typeless storage.
 * R16G16_FLOAT has TWO half components (four bytes per texel); R32 depth
 * components are IEEE float values, not the low four bytes of a double.
 * Numeric PNGs retain the historical whole-image min/max normalization. */
inline bool decode_image(DXGI_FORMAT f,const uint8_t*src,size_t pitch,unsigned w,unsigned h,std::vector<uint8_t>&out,unsigned&channels,double&lo,double&hi){
 size_t bpp=0;bool raw=false;
 switch(f){
 case DXGI_FORMAT_R8G8B8A8_UNORM:case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
 case DXGI_FORMAT_B8G8R8A8_UNORM:case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:channels=4;bpp=4;raw=true;break;
 case DXGI_FORMAT_R8G8_UNORM:channels=2;bpp=2;raw=true;break;
 case DXGI_FORMAT_R8_UNORM:channels=1;bpp=1;raw=true;break;
 case DXGI_FORMAT_R16G16B16A16_FLOAT:channels=4;bpp=8;break;
 case DXGI_FORMAT_R11G11B10_FLOAT:channels=3;bpp=4;break;
 case DXGI_FORMAT_R10G10B10A2_UNORM:channels=4;bpp=4;break;
 case DXGI_FORMAT_R16G16_FLOAT:channels=2;bpp=4;break;
 case DXGI_FORMAT_R16_UNORM:case DXGI_FORMAT_D16_UNORM:case DXGI_FORMAT_R16_FLOAT:channels=1;bpp=2;break;
 case DXGI_FORMAT_R32_FLOAT:case DXGI_FORMAT_D32_FLOAT:
 case DXGI_FORMAT_D24_UNORM_S8_UINT:case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:channels=1;bpp=4;break;
 case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:channels=1;bpp=8;break;
 default:return false;
 }
 if(!src||!w||!h||w>8192||h>8192||pitch<(size_t)w*bpp||
    (h>1&&pitch>(SIZE_MAX-(size_t)w*bpp)/(h-1)))return false;
 out.resize((size_t)w*h*channels);lo=std::numeric_limits<double>::infinity();hi=-lo;
 if(raw){
  for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){
   const uint8_t*p=src+(size_t)y*pitch+(size_t)x*bpp;uint8_t*q=out.data()+((size_t)y*w+x)*channels;
   for(unsigned k=0;k<channels;++k){unsigned c=k;
    if((f==DXGI_FORMAT_B8G8R8A8_UNORM||f==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)&&k<3)c=2-k;
    q[k]=p[c];lo=std::min(lo,(double)q[k]);hi=std::max(hi,(double)q[k]);
   }
  }
  return true;
 }
 auto values=[&](const uint8_t*p,double*a){
  uint32_t v=0;uint16_t hs[4]{};
  switch(f){
  case DXGI_FORMAT_R16G16B16A16_FLOAT:std::memcpy(hs,p,8);for(unsigned k=0;k<4;++k)a[k]=half(hs[k]);break;
  case DXGI_FORMAT_R11G11B10_FLOAT:std::memcpy(&v,p,4);a[0]=uf11(v&2047,6);a[1]=uf11((v>>11)&2047,6);a[2]=uf11((v>>22)&1023,5);break;
  case DXGI_FORMAT_R10G10B10A2_UNORM:std::memcpy(&v,p,4);a[0]=(v&1023)/1023.0;a[1]=((v>>10)&1023)/1023.0;a[2]=((v>>20)&1023)/1023.0;a[3]=((v>>30)&3)/3.0;break;
  case DXGI_FORMAT_R16G16_FLOAT:std::memcpy(hs,p,4);a[0]=half(hs[0]);a[1]=half(hs[1]);break;
  case DXGI_FORMAT_R16_UNORM:case DXGI_FORMAT_D16_UNORM:std::memcpy(hs,p,2);a[0]=hs[0]/65535.0;break;
  case DXGI_FORMAT_R16_FLOAT:std::memcpy(hs,p,2);a[0]=half(hs[0]);break;
  case DXGI_FORMAT_R32_FLOAT:case DXGI_FORMAT_D32_FLOAT:
  case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:{float v;std::memcpy(&v,p,4);a[0]=v;break;}
  case DXGI_FORMAT_D24_UNORM_S8_UINT:case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:std::memcpy(&v,p,4);a[0]=(v&0xffffff)/16777215.0;break;
  default:break; // Exhausted by the supported-format preflight above.
  }
  for(unsigned k=0;k<channels;++k)if(!std::isfinite(a[k]))a[k]=0;
 };
 for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){
  double a[4]{};values(src+(size_t)y*pitch+(size_t)x*bpp,a);
  for(unsigned k=0;k<channels;++k){lo=std::min(lo,a[k]);hi=std::max(hi,a[k]);}
 }
 double span=hi-lo;if(span==0)span=1;
 for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){
  double a[4]{};values(src+(size_t)y*pitch+(size_t)x*bpp,a);
  for(unsigned k=0;k<channels;++k){double q=(a[k]-lo)/span;
   out[((size_t)y*w+x)*channels+k]=(uint8_t)std::lround(std::max(0.0,std::min(1.0,q))*255.0);
  }
 }
 return true;
}
inline ViewImage read_texture(ID3D11DeviceContext*c,ID3D11Texture2D*t,DXGI_FORMAT f,unsigned mip,unsigned slice,const std::string&path){ViewImage result;if(!t)return result;D3D11_TEXTURE2D_DESC d{};t->GetDesc(&d);if(d.SampleDesc.Count!=1||mip>=d.MipLevels||slice>=d.ArraySize)return result;unsigned w=std::max(1u,d.Width>>mip),h=std::max(1u,d.Height>>mip);if(w>8192||h>8192)return result;D3D11_TEXTURE2D_DESC s{};s.Width=w;s.Height=h;s.MipLevels=1;s.ArraySize=1;s.Format=d.Format;s.SampleDesc.Count=1;s.Usage=D3D11_USAGE_STAGING;s.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ID3D11Device*dev=nullptr;c->GetDevice(&dev);ID3D11Texture2D*st=nullptr;if(dev&&SUCCEEDED(dev->CreateTexture2D(&s,nullptr,&st))){unsigned sub=mip+slice*d.MipLevels;c->CopySubresourceRegion(st,0,0,0,0,t,sub,nullptr);D3D11_MAPPED_SUBRESOURCE m{};if(SUCCEEDED(c->Map(st,0,D3D11_MAP_READ,0,&m))){std::vector<uint8_t> pix;double lo=0,hi=0;unsigned ch=0;if(decode_image(f,(const uint8_t*)m.pData,m.RowPitch,w,h,pix,ch,lo,hi)&&png(path,w,h,ch,pix.data(),(size_t)w*ch)){result={w,h,ch,lo,hi,true};}c->Unmap(st,0);}st->Release();}if(dev)dev->Release();t->Release();return result;}
inline ViewImage read_view(ID3D11DeviceContext*c,ID3D11View*v,DXGI_FORMAT f,unsigned mip,unsigned slice,const std::string&path){if(!v)return {};ID3D11Resource*r=nullptr;v->GetResource(&r);if(!r)return {};ID3D11Texture2D*t=nullptr;HRESULT q=r->QueryInterface(__uuidof(ID3D11Texture2D),(void**)&t);r->Release();if(FAILED(q)||!t)return {};return read_texture(c,t,f,mip,slice,path);}
inline bool shader_blob(ID3D11DeviceChild*s,const std::string&dir,std::string&hash){if(!s)return false;UINT n=0;if(FAILED(s->GetPrivateData(shader_blob_guid,&n,nullptr))||!n||n>(1u<<20)){char hx[64];UINT m=64;if(SUCCEEDED(s->GetPrivateData(shader_hash_guid,&m,hx))&&m==64)hash.assign(hx,64);return false;}std::vector<uint8_t>b(n);if(FAILED(s->GetPrivateData(shader_blob_guid,&n,b.data())))return false;hash=sha256(b.data(),n);std::string path=dir+"/shader-"+hash+".dxbc";FILE*f=std::fopen(path.c_str(),"rb");if(f){std::fclose(f);return true;}f=std::fopen(path.c_str(),"wb");if(!f)return false;bool ok=std::fwrite(b.data(),1,b.size(),f)==b.size();std::fclose(f);return ok;}
inline void view_selection(ID3D11RenderTargetView*v,DXGI_FORMAT&format,unsigned&mip,unsigned&slice){mip=slice=0;format=DXGI_FORMAT_UNKNOWN;if(!v)return;D3D11_RENDER_TARGET_VIEW_DESC d{};v->GetDesc(&d);format=d.Format;if(d.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2D)mip=d.Texture2D.MipSlice;else if(d.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2DARRAY){mip=d.Texture2DArray.MipSlice;slice=d.Texture2DArray.FirstArraySlice;}else if(d.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY)slice=d.Texture2DMSArray.FirstArraySlice;}
inline void view_selection(ID3D11ShaderResourceView*v,DXGI_FORMAT&format,unsigned&mip,unsigned&slice){mip=slice=0;format=DXGI_FORMAT_UNKNOWN;if(!v)return;D3D11_SHADER_RESOURCE_VIEW_DESC d{};v->GetDesc(&d);format=d.Format;if(d.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D)mip=d.Texture2D.MostDetailedMip;else if(d.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2DARRAY){mip=d.Texture2DArray.MostDetailedMip;slice=d.Texture2DArray.FirstArraySlice;}else if(d.ViewDimension==D3D11_SRV_DIMENSION_TEXTURECUBE)mip=d.TextureCube.MostDetailedMip;else if(d.ViewDimension==D3D11_SRV_DIMENSION_TEXTURECUBEARRAY){mip=d.TextureCubeArray.MostDetailedMip;slice=d.TextureCubeArray.First2DArrayFace;}else if(d.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY)slice=d.Texture2DMSArray.FirstArraySlice;}
inline void view_selection(ID3D11DepthStencilView*v,DXGI_FORMAT&format,unsigned&mip,unsigned&slice){mip=slice=0;format=DXGI_FORMAT_UNKNOWN;if(!v)return;D3D11_DEPTH_STENCIL_VIEW_DESC d{};v->GetDesc(&d);format=d.Format;if(d.ViewDimension==D3D11_DSV_DIMENSION_TEXTURE2D)mip=d.Texture2D.MipSlice;else if(d.ViewDimension==D3D11_DSV_DIMENSION_TEXTURE2DARRAY){mip=d.Texture2DArray.MipSlice;slice=d.Texture2DArray.FirstArraySlice;}else if(d.ViewDimension==D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY)slice=d.Texture2DMSArray.FirstArraySlice;}
inline bool view_size(ID3D11View*v,unsigned&width,unsigned&height){width=height=0;if(!v)return false;ID3D11Resource*r=nullptr;v->GetResource(&r);if(!r)return false;ID3D11Texture2D*t=nullptr;bool ok=SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D),(void**)&t));r->Release();if(!ok)return false;D3D11_TEXTURE2D_DESC d{};t->GetDesc(&d);width=d.Width;height=d.Height;t->Release();return true;}
inline std::string buffer_hex(ID3D11DeviceContext*c,ID3D11Buffer*b){if(!b)return {};D3D11_BUFFER_DESC d{};b->GetDesc(&d);if(!d.ByteWidth||d.ByteWidth>65536)return {};D3D11_BUFFER_DESC sd{};sd.ByteWidth=d.ByteWidth;sd.Usage=D3D11_USAGE_STAGING;sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ID3D11Device*dev=nullptr;c->GetDevice(&dev);ID3D11Buffer*st=nullptr;std::string out;if(dev&&SUCCEEDED(dev->CreateBuffer(&sd,nullptr,&st))){c->CopyResource(st,b);D3D11_MAPPED_SUBRESOURCE m{};if(SUCCEEDED(c->Map(st,0,D3D11_MAP_READ,0,&m))){static const char h[]="0123456789abcdef";const auto*p=(const uint8_t*)m.pData;out.reserve((size_t)d.ByteWidth*2);for(unsigned i=0;i<d.ByteWidth;++i){out.push_back(h[p[i]>>4]);out.push_back(h[p[i]&15]);}c->Unmap(st,0);}st->Release();}if(dev)dev->Release();return out;}
struct BufferFile {unsigned byte_width=0,bytes_saved=0;std::string file,hash;const char*status="disabled";};
/* Optional whole-buffer snapshots, capped at8MiB per bound VB/IB. Never
 * silently truncate: an oversized/unreadable resource has a reason and0 bytes.
 * Content-addressed files deduplicate repeated bindings within this frame. */
inline BufferFile save_buffer(State&s,ID3D11DeviceContext*c,ID3D11Buffer*b){
 BufferFile out;if(!s.geometry)return out;if(!b){out.status="unbound";return out;}
 D3D11_BUFFER_DESC d{};b->GetDesc(&d);out.byte_width=d.ByteWidth;
 if(!d.ByteWidth||d.ByteWidth>(8u<<20)){out.status="byte-limit";return out;}
 ID3D11Device*dev=nullptr;c->GetDevice(&dev);if(!dev){out.status="no-device";return out;}
 D3D11_BUFFER_DESC sd{};sd.ByteWidth=d.ByteWidth;sd.Usage=D3D11_USAGE_STAGING;sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
 ID3D11Buffer*st=nullptr;HRESULT hr=dev->CreateBuffer(&sd,nullptr,&st);dev->Release();
 if(FAILED(hr)||!st){if(st)st->Release();out.status="staging-failed";return out;}
 c->CopyResource(st,b);D3D11_MAPPED_SUBRESOURCE m{};hr=c->Map(st,0,D3D11_MAP_READ,0,&m);
 if(FAILED(hr)||!m.pData){if(SUCCEEDED(hr))c->Unmap(st,0);st->Release();out.status="map-failed";return out;}
 out.hash=sha256((const uint8_t*)m.pData,d.ByteWidth);out.file="buffer-"+out.hash+".bin";
 bool ok=s.saved_buffers.count(out.hash)!=0;
 if(!ok){FILE*f=std::fopen((s.dir+"/"+out.file).c_str(),"wb");if(f){ok=std::fwrite(m.pData,1,d.ByteWidth,f)==d.ByteWidth;int rc=std::fclose(f);ok=ok&&rc==0;}if(ok)s.saved_buffers.insert(out.hash);}
 c->Unmap(st,0);st->Release();out.status=ok?"saved":"write-failed";if(ok)out.bytes_saved=d.ByteWidth;else out.file.clear();return out;
}
inline void buffer_file_json(FILE*f,const BufferFile&b){
 std::fprintf(f,",\"byte_width\":%u,\"bytes_saved\":%u,\"capture_status\":\"%s\",\"data_file\":\"%s\",\"data_sha256\":\"%s\"",b.byte_width,b.bytes_saved,b.status,b.file.c_str(),b.hash.c_str());
}
/* R21 se64-opus-firecolor3: raw texel dump of one bound SRV (se64.rendiaggo "<span> <images> <lo> <hi>
 * [geometry]", draws lo..hi of the capture). Texture2D only; the view's most detailed mip and first
 * slice (array views: up to 8 slices, concatenated, "slices" in the JSON) are copied GPU->STAGING with CopySubresourceRegion (no sampling, no swizzle, no format
 * conversion) and written as tight rows (blocks for BC) to content-addressed tex-<sha256>.bin.
 * Returns a JSON object; failures carry a reason and no file. Never touches guest state. */
inline unsigned raw_unit_bytes(DXGI_FORMAT f,unsigned&edge){edge=1;switch(f){
 case DXGI_FORMAT_BC1_TYPELESS:case DXGI_FORMAT_BC1_UNORM:case DXGI_FORMAT_BC1_UNORM_SRGB:case DXGI_FORMAT_BC4_TYPELESS:case DXGI_FORMAT_BC4_UNORM:case DXGI_FORMAT_BC4_SNORM:edge=4;return 8;
 case DXGI_FORMAT_BC2_TYPELESS:case DXGI_FORMAT_BC2_UNORM:case DXGI_FORMAT_BC2_UNORM_SRGB:case DXGI_FORMAT_BC3_TYPELESS:case DXGI_FORMAT_BC3_UNORM:case DXGI_FORMAT_BC3_UNORM_SRGB:
 case DXGI_FORMAT_BC5_TYPELESS:case DXGI_FORMAT_BC5_UNORM:case DXGI_FORMAT_BC5_SNORM:case DXGI_FORMAT_BC6H_TYPELESS:case DXGI_FORMAT_BC6H_UF16:case DXGI_FORMAT_BC6H_SF16:
 case DXGI_FORMAT_BC7_TYPELESS:case DXGI_FORMAT_BC7_UNORM:case DXGI_FORMAT_BC7_UNORM_SRGB:edge=4;return 16;
 case DXGI_FORMAT_R32G32B32A32_TYPELESS:case DXGI_FORMAT_R32G32B32A32_FLOAT:case DXGI_FORMAT_R32G32B32A32_UINT:case DXGI_FORMAT_R32G32B32A32_SINT:return 16;
 case DXGI_FORMAT_R16G16B16A16_TYPELESS:case DXGI_FORMAT_R16G16B16A16_FLOAT:case DXGI_FORMAT_R16G16B16A16_UNORM:case DXGI_FORMAT_R16G16B16A16_SNORM:case DXGI_FORMAT_R16G16B16A16_UINT:case DXGI_FORMAT_R16G16B16A16_SINT:
 case DXGI_FORMAT_R32G32_TYPELESS:case DXGI_FORMAT_R32G32_FLOAT:case DXGI_FORMAT_R32G32_UINT:case DXGI_FORMAT_R32G32_SINT:return 8;
 case DXGI_FORMAT_R8G8B8A8_TYPELESS:case DXGI_FORMAT_R8G8B8A8_UNORM:case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:case DXGI_FORMAT_R8G8B8A8_SNORM:case DXGI_FORMAT_R8G8B8A8_UINT:case DXGI_FORMAT_R8G8B8A8_SINT:
 case DXGI_FORMAT_B8G8R8A8_TYPELESS:case DXGI_FORMAT_B8G8R8A8_UNORM:case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:case DXGI_FORMAT_B8G8R8X8_TYPELESS:case DXGI_FORMAT_B8G8R8X8_UNORM:case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
 case DXGI_FORMAT_R10G10B10A2_TYPELESS:case DXGI_FORMAT_R10G10B10A2_UNORM:case DXGI_FORMAT_R11G11B10_FLOAT:case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
 case DXGI_FORMAT_R16G16_TYPELESS:case DXGI_FORMAT_R16G16_FLOAT:case DXGI_FORMAT_R16G16_UNORM:case DXGI_FORMAT_R16G16_SNORM:case DXGI_FORMAT_R32_TYPELESS:case DXGI_FORMAT_R32_FLOAT:case DXGI_FORMAT_R32_UINT:return 4;
 case DXGI_FORMAT_B5G6R5_UNORM:case DXGI_FORMAT_B5G5R5A1_UNORM:case DXGI_FORMAT_B4G4R4A4_UNORM:case DXGI_FORMAT_R8G8_TYPELESS:case DXGI_FORMAT_R8G8_UNORM:case DXGI_FORMAT_R8G8_SNORM:
 case DXGI_FORMAT_R16_TYPELESS:case DXGI_FORMAT_R16_FLOAT:case DXGI_FORMAT_R16_UNORM:case DXGI_FORMAT_D16_UNORM:return 2;
 case DXGI_FORMAT_R24G8_TYPELESS:case DXGI_FORMAT_D24_UNORM_S8_UINT:case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:case DXGI_FORMAT_X24_TYPELESS_G8_UINT:case DXGI_FORMAT_D32_FLOAT:return 4; /* dsdiag: depth maps (shadow mask replay) */
 case DXGI_FORMAT_R32G8X24_TYPELESS:case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:return 8;
 case DXGI_FORMAT_R8_TYPELESS:case DXGI_FORMAT_R8_UNORM:case DXGI_FORMAT_R8_SNORM:case DXGI_FORMAT_A8_UNORM:return 1;
 default:return 0;}}
inline std::string dump_srv_raw(State&s,ID3D11DeviceContext*c,ID3D11ShaderResourceView*v){
 char b[800];const char*status="ok";D3D11_SHADER_RESOURCE_VIEW_DESC vd{};D3D11_TEXTURE2D_DESC d{};unsigned mip=0,slice=0,slices=1,w=0,h=0,unit=0,edge=1;uint64_t row=0,rows=0;std::string file,hash;
 ID3D11Resource*r=nullptr;ID3D11Texture2D*t=nullptr;ID3D11Texture2D*st=nullptr;ID3D11Device*dev=nullptr;
 v->GetDesc(&vd);v->GetResource(&r);
 do{
  if(!r||FAILED(r->QueryInterface(__uuidof(ID3D11Texture2D),(void**)&t))||!t){status="not-texture2d";break;}
  t->GetDesc(&d);
  if(vd.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D)mip=vd.Texture2D.MostDetailedMip;
  else if(vd.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2DARRAY){mip=vd.Texture2DArray.MostDetailedMip;slice=vd.Texture2DArray.FirstArraySlice;}
  else if(vd.ViewDimension==D3D11_SRV_DIMENSION_TEXTURECUBE)mip=vd.TextureCube.MostDetailedMip;
  if(d.SampleDesc.Count!=1){status="multisample";break;}
  if(mip>=d.MipLevels||slice>=d.ArraySize){status="bad-subresource";break;}
  unit=raw_unit_bytes(d.Format,edge);if(!unit){status="unknown-format";break;}
  w=std::max(1u,d.Width>>mip);h=std::max(1u,d.Height>>mip);row=(uint64_t)((w+edge-1)/edge)*unit;rows=(h+edge-1)/edge;
  if(vd.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2DARRAY)slices=std::min(std::min(vd.Texture2DArray.ArraySize,d.ArraySize-slice),8u); /* dsdiag: every slice of an array view (shadow cascades), concatenated */
  if(row*rows*slices>(32u<<20)){status="byte-limit";break;}
  c->GetDevice(&dev);if(!dev){status="no-device";break;}
  D3D11_TEXTURE2D_DESC sd=d;sd.Width=edge>1?(unsigned)((w+3)&~3u):w;sd.Height=edge>1?(unsigned)((h+3)&~3u):h;sd.MipLevels=1;sd.ArraySize=1;sd.Usage=D3D11_USAGE_STAGING;sd.BindFlags=0;sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;sd.MiscFlags=0;
  if(FAILED(dev->CreateTexture2D(&sd,nullptr,&st))||!st){status="staging-failed";break;}
  std::vector<uint8_t> tight((size_t)(row*rows*slices));bool copied=true;
  for(unsigned k=0;k<slices&&copied;++k){
   c->CopySubresourceRegion(st,0,0,0,0,t,D3D11CalcSubresource(mip,slice+k,d.MipLevels),nullptr);
   D3D11_MAPPED_SUBRESOURCE m{};if(FAILED(c->Map(st,0,D3D11_MAP_READ,0,&m))||!m.pData){status="map-failed";copied=false;break;}
   if(m.RowPitch<row){c->Unmap(st,0);status="pitch";copied=false;break;}
   for(uint64_t y=0;y<rows;++y)std::memcpy(tight.data()+(k*rows+y)*row,(const uint8_t*)m.pData+y*m.RowPitch,(size_t)row);
   c->Unmap(st,0);}
  if(!copied)break;
  hash=sha256(tight.data(),tight.size());file="tex-"+hash+".bin";
  if(!s.saved_textures.count(hash)){FILE*f=std::fopen((s.dir+"/"+file).c_str(),"wb");bool ok=f&&std::fwrite(tight.data(),1,tight.size(),f)==tight.size();if(f)ok=(std::fclose(f)==0)&&ok;if(!ok){status="write-failed";file.clear();break;}s.saved_textures.insert(hash);}
 }while(0);
 if(st)st->Release();if(dev)dev->Release();if(t)t->Release();if(r)r->Release();
 std::snprintf(b,sizeof b,"{\"status\":\"%s\",\"file\":\"%s\",\"sha256\":\"%s\",\"view_format_id\":%u,\"view_dimension\":%u,\"resource_format_id\":%u,\"resource_format\":\"%s\",\"resource_width\":%u,\"resource_height\":%u,\"mip_levels\":%u,\"array_size\":%u,\"usage\":%u,\"bind\":%u,\"cpu\":%u,\"misc\":%u,\"dump_mip\":%u,\"dump_slice\":%u,\"dump_width\":%u,\"dump_height\":%u,\"row_bytes\":%llu,\"rows\":%llu,\"slices\":%u}",
  status,file.c_str(),hash.c_str(),(unsigned)vd.Format,(unsigned)vd.ViewDimension,(unsigned)d.Format,fmt(d.Format),d.Width,d.Height,d.MipLevels,d.ArraySize,(unsigned)d.Usage,d.BindFlags,d.CPUAccessFlags,d.MiscFlags,mip,slice,w,h,(unsigned long long)row,(unsigned long long)rows,slices);
 return b;
}
inline void capture(State&s,ID3D11DeviceContext*c,const char*draw_args){
 if(!s.active())return;
 bool dump_now=s.retain&&s.dump_lo&&s.draw+1>=s.dump_lo&&s.draw+1<=s.dump_hi;
 if(s.retain)s.geometry=s.go_geometry&&(!s.dump_lo||dump_now); /* firecolor3: geometry from the go file, only for lo..hi when given */
 bool img_now=s.images&&(!s.retain||!s.dump_lo||dump_now); /* dsdiag: go-file images only for draws lo..hi when given (a whole 1080p frame of per-draw PNGs reached 43 GB on 2026-11-18) */
 ID3D11RenderTargetView*rt[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView*ds=nullptr;c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,rt,&ds);
 ID3D11BlendState*bs=nullptr;float bf[4]{};UINT mask=0;c->OMGetBlendState(&bs,bf,&mask);ID3D11DepthStencilState*dss=nullptr;UINT ref=0;c->OMGetDepthStencilState(&dss,&ref);ID3D11RasterizerState*rs=nullptr;c->RSGetState(&rs);D3D11_BLEND_DESC bd{};D3D11_DEPTH_STENCIL_DESC dd{};D3D11_RASTERIZER_DESC rd{};if(bs)bs->GetDesc(&bd);if(dss)dss->GetDesc(&dd);if(rs)rs->GetDesc(&rd);
 D3D11_VIEWPORT vp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};UINT nv=std::size(vp);c->RSGetViewports(&nv,vp);D3D11_RECT sc[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};UINT ns=std::size(sc);c->RSGetScissorRects(&ns,sc);ID3D11InputLayout*il=nullptr;c->IAGetInputLayout(&il);D3D11_PRIMITIVE_TOPOLOGY top{};c->IAGetPrimitiveTopology(&top);ID3D11Buffer*ib=nullptr;DXGI_FORMAT ifmt{};UINT ioff=0;c->IAGetIndexBuffer(&ib,&ifmt,&ioff);ID3D11Buffer*vb[16]{};UINT stride[16]{},off[16]{};c->IAGetVertexBuffers(0,16,vb,stride,off);
 ID3D11VertexShader*vs=nullptr;ID3D11PixelShader*ps=nullptr;c->VSGetShader(&vs,nullptr,nullptr);c->PSGetShader(&ps,nullptr,nullptr);ID3D11Buffer*vpcb[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT]{};ID3D11Buffer*ppcb[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT]{};ID3D11ShaderResourceView*psrv[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};ID3D11SamplerState*psamp[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT]{};c->VSGetConstantBuffers(0,D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT,vpcb);c->PSGetConstantBuffers(0,D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT,ppcb);c->PSGetShaderResources(0,D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT,psrv);c->PSGetSamplers(0,D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT,psamp);
 char file[80];std::snprintf(file,sizeof(file),"draw-%06llu.json",(unsigned long long)++s.draw);std::string jp=s.dir+"/"+file,vhash,phash;bool vblob=shader_blob(vs,s.dir,vhash),pblob=shader_blob(ps,s.dir,phash);
 if(s.retain&&!s.dump_ps.empty()&&phash.compare(0,s.dump_ps.size(),s.dump_ps)!=0){dump_now=false;if(s.dump_lo)img_now=false;s.geometry=false;} /* dsdiag: PS-hash filter */
 struct Meta{DXGI_FORMAT format=DXGI_FORMAT_UNKNOWN;unsigned mip=0,slice=0,w=0,h=0;ViewImage image;};Meta rtm[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT],sm[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT],dm;
 for(unsigned i=0;i<D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;++i)if(rt[i]){view_selection(rt[i],rtm[i].format,rtm[i].mip,rtm[i].slice);view_size(rt[i],rtm[i].w,rtm[i].h);rtm[i].w=std::max(1u,rtm[i].w>>rtm[i].mip);rtm[i].h=std::max(1u,rtm[i].h>>rtm[i].mip);char p[128];std::snprintf(p,sizeof(p),"%s/draw-%06llu-rt%u.png",s.dir.c_str(),(unsigned long long)s.draw,i);rtm[i].image=!img_now?ViewImage{}:read_view(c,rt[i],rtm[i].format,rtm[i].mip,rtm[i].slice,p);}
 for(unsigned i=0;i<D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;++i)if(psrv[i]){view_selection(psrv[i],sm[i].format,sm[i].mip,sm[i].slice);view_size(psrv[i],sm[i].w,sm[i].h);sm[i].w=std::max(1u,sm[i].w>>sm[i].mip);sm[i].h=std::max(1u,sm[i].h>>sm[i].mip);char p[128];std::snprintf(p,sizeof(p),"%s/draw-%06llu-srv%u.png",s.dir.c_str(),(unsigned long long)s.draw,i);sm[i].image=!img_now?ViewImage{}:read_view(c,psrv[i],sm[i].format,sm[i].mip,sm[i].slice,p);}
 if(ds){view_selection(ds,dm.format,dm.mip,dm.slice);view_size(ds,dm.w,dm.h);dm.w=std::max(1u,dm.w>>dm.mip);dm.h=std::max(1u,dm.h>>dm.mip);char p[128];std::snprintf(p,sizeof(p),"%s/draw-%06llu-depth.png",s.dir.c_str(),(unsigned long long)s.draw);dm.image=!img_now?ViewImage{}:read_view(c,ds,dm.format,dm.mip,dm.slice,p);}
 FILE*f=std::fopen(jp.c_str(),"wb");if(f){
 std::fprintf(f,"{\"frame\":%llu,\"draw\":%llu,\"draw_args\":%s,\"topology\":%u,\"input_layout\":\"%p\",\"vs\":\"%p\",\"vs_dxbc_sha256\":\"%s\",\"vs_dxbc_file\":\"%s\",\"vs_dxbc_saved\":%s,\"ps\":\"%p\",\"ps_dxbc_sha256\":\"%s\",\"ps_dxbc_file\":\"%s\",\"ps_dxbc_saved\":%s,\"index_buffer\":{\"object\":\"%p\",\"format\":\"%s\",\"offset\":%u",(unsigned long long)s.frame,(unsigned long long)s.draw,draw_args,(unsigned)top,(void*)il,(void*)vs,vhash.c_str(),vblob?("shader-"+vhash+".dxbc").c_str():"",vblob?"true":"false",(void*)ps,phash.c_str(),pblob?("shader-"+phash+".dxbc").c_str():"",pblob?"true":"false",(void*)ib,fmt(ifmt),ioff);
 buffer_file_json(f,save_buffer(s,c,ib));std::fprintf(f,"},\"geometry_capture_enabled\":%s,\"input_layout_elements\":%s,\"vertex_buffers\":[",s.geometry?"true":"false",s.geometry&&!layout_json(il).empty()?layout_json(il).c_str():"null");
 for(unsigned i=0;i<16;++i){std::fprintf(f,"%s{\"object\":\"%p\",\"stride\":%u,\"offset\":%u",i?",":"",(void*)vb[i],stride[i],off[i]);buffer_file_json(f,save_buffer(s,c,vb[i]));std::fprintf(f,"}");}
 for(unsigned stage=0;stage<2;++stage){ID3D11Buffer**cbs=stage?ppcb:vpcb;std::fprintf(f,"],\"%s_constant_buffers\":[",stage?"pixel":"vertex");for(unsigned i=0;i<D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;++i){D3D11_BUFFER_DESC x{};if(cbs[i])cbs[i]->GetDesc(&x);std::string bytes=buffer_hex(c,cbs[i]);std::fprintf(f,"%s{\"slot\":%u,\"object\":\"%p\",\"byte_width\":%u,\"bytes_hex\":\"%s\"}",i?",":"",i,(void*)cbs[i],x.ByteWidth,bytes.c_str());}}
 std::fprintf(f,"],\"render_targets\":[");for(unsigned i=0;i<D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;++i){Meta&m=rtm[i];std::fprintf(f,"%s{\"slot\":%u,\"object\":\"%p\",\"format\":\"%s\",\"width\":%u,\"height\":%u,\"mip\":%u,\"slice\":%u,\"format_id\":%u,\"png\":\"draw-%06llu-rt%u.png\",\"png_ok\":%s,\"min\":%.9g,\"max\":%.9g}",i?",":"",i,(void*)rt[i],fmt(m.format),m.w,m.h,m.mip,m.slice,(unsigned)m.format,(unsigned long long)s.draw,i,m.image.ok?"true":"false",m.image.minimum,m.image.maximum);}
 std::fprintf(f,"],\"pixel_srvs\":[");for(unsigned i=0;i<D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;++i){Meta&m=sm[i];std::fprintf(f,"%s{\"slot\":%u,\"object\":\"%p\",\"format\":\"%s\",\"width\":%u,\"height\":%u,\"mip\":%u,\"slice\":%u,\"format_id\":%u,\"png\":\"draw-%06llu-srv%u.png\",\"png_ok\":%s,\"min\":%.9g,\"max\":%.9g,\"raw\":%s}",i?",":"",i,(void*)psrv[i],fmt(m.format),m.w,m.h,m.mip,m.slice,(unsigned)m.format,(unsigned long long)s.draw,i,m.image.ok?"true":"false",m.image.minimum,m.image.maximum,dump_now&&psrv[i]?dump_srv_raw(s,c,psrv[i]).c_str():"null");}
 std::fprintf(f,"],\"pixel_samplers\":[");for(unsigned i=0;i<D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;++i){D3D11_SAMPLER_DESC x{};if(psamp[i])psamp[i]->GetDesc(&x);std::fprintf(f,"%s{\"slot\":%u,\"object\":\"%p\",\"filter\":%u,\"address_u\":%u,\"address_v\":%u,\"address_w\":%u,\"comparison_func\":%u}",i?",":"",i,(void*)psamp[i],x.Filter,x.AddressU,x.AddressV,x.AddressW,x.ComparisonFunc);}
 std::fprintf(f,"],\"depth_state\":{\"depth_enable\":%u,\"write_mask\":%u,\"func\":%u,\"stencil_enable\":%u,\"stencil_read_mask\":%u,\"stencil_write_mask\":%u,\"front_func\":%u,\"back_func\":%u,\"reference\":%u},\"blend_state\":{\"alpha_to_coverage\":%u,\"independent\":%u,\"enable\":%u,\"src\":%u,\"dst\":%u,\"op\":%u,\"write_mask\":%u,\"sample_mask\":%u},\"rasterizer\":{\"fill\":%u,\"cull\":%u,\"front_ccw\":%u,\"depth_clip\":%u,\"scissor\":%u,\"depth_bias\":%d,\"depth_bias_clamp\":%.9g,\"slope_scaled_depth_bias\":%.9g},\"viewports\":[",dd.DepthEnable,dd.DepthWriteMask,dd.DepthFunc,dd.StencilEnable,dd.StencilReadMask,dd.StencilWriteMask,dd.FrontFace.StencilFunc,dd.BackFace.StencilFunc,ref,bd.AlphaToCoverageEnable,bd.IndependentBlendEnable,bd.RenderTarget[0].BlendEnable,bd.RenderTarget[0].SrcBlend,bd.RenderTarget[0].DestBlend,bd.RenderTarget[0].BlendOp,bd.RenderTarget[0].RenderTargetWriteMask,mask,rd.FillMode,rd.CullMode,rd.FrontCounterClockwise,rd.DepthClipEnable,rd.ScissorEnable,rd.DepthBias,rd.DepthBiasClamp,rd.SlopeScaledDepthBias);
 for(unsigned i=0;i<nv;++i)std::fprintf(f,"%s{\"x\":%.6g,\"y\":%.6g,\"width\":%.6g,\"height\":%.6g,\"min_depth\":%.6g,\"max_depth\":%.6g}",i?",":"",vp[i].TopLeftX,vp[i].TopLeftY,vp[i].Width,vp[i].Height,vp[i].MinDepth,vp[i].MaxDepth);std::fprintf(f,"],\"scissors\":[");for(unsigned i=0;i<ns;++i)std::fprintf(f,"%s[%ld,%ld,%ld,%ld]",i?",":"",(long)sc[i].left,(long)sc[i].top,(long)sc[i].right,(long)sc[i].bottom);
 std::fprintf(f,"],\"rt0\":{\"object\":\"%p\",\"format\":\"%s\",\"width\":%u,\"height\":%u},\"depth\":{\"format\":\"%s\",\"width\":%u,\"height\":%u,\"png\":\"draw-%06llu-depth.png\",\"png_ok\":%s,\"min\":%.9g,\"max\":%.9g},\"state_calls\":[",(void*)rt[0],fmt(rtm[0].format),rtm[0].w,rtm[0].h,fmt(dm.format),dm.w,dm.h,(unsigned long long)s.draw,dm.image.ok?"true":"false",dm.image.minimum,dm.image.maximum);for(size_t i=0;i<s.calls.size();++i)std::fprintf(f,"%s%s",i?",":"",s.calls[i].c_str());std::fprintf(f,"]}\n");std::fclose(f);s.calls.clear();}
 for(auto*x:rt)if(x)x->Release();if(ds)ds->Release();if(bs)bs->Release();if(dss)dss->Release();if(rs)rs->Release();if(il)il->Release();if(ib)ib->Release();for(auto*x:vb)if(x)x->Release();if(vs)vs->Release();if(ps)ps->Release();for(auto*x:vpcb)if(x)x->Release();for(auto*x:ppcb)if(x)x->Release();for(auto*x:psrv)if(x)x->Release();for(auto*x:psamp)if(x)x->Release();}
/* Observe the actual buffer handed to Present, including selected frames with
 * no direct draws. Never call Present here or change its guest HRESULT. */
inline void capture_present(State &s, IDXGISwapChain *swap,
                            ID3D11DeviceContext *context,
                            unsigned interval, unsigned flags) {
  if (!s.active()) return;
  DXGI_SWAP_CHAIN_DESC desc{};
  D3D11_TEXTURE2D_DESC texture{};
  HRESULT desc_hr = swap ? swap->GetDesc(&desc) : E_POINTER;
  ID3D11Texture2D *buffer = nullptr;
  HRESULT buffer_hr = swap ? swap->GetBuffer(0, __uuidof(ID3D11Texture2D),
                             reinterpret_cast<void **>(&buffer)) : E_POINTER;
  ViewImage image;
  if (buffer) {
    buffer->GetDesc(&texture);
    if (SUCCEEDED(buffer_hr) && context && texture.SampleDesc.Count == 1 &&
        texture.Width && texture.Width <= 8192 && texture.Height && texture.Height <= 8192) {
      /* read_texture consumes this reference on its validated extent path. */
      image = read_texture(context, buffer, texture.Format, 0, 0,
                           s.dir + "/present-source.png");
    } else buffer->Release();
  }
  FILE *out = std::fopen((s.dir + "/present.json").c_str(), "wb");
  if (!out) return;
  std::fprintf(out,
    "{\"frame\":%llu,\"direct_draws_captured\":%llu,\"sync_interval\":%u,\"flags\":%u,"
    "\"get_desc_hresult\":%u,\"get_buffer_hresult\":%u,"
    "\"swapchain\":{\"width\":%u,\"height\":%u,\"format\":%u,\"samples\":%u,"
    "\"quality\":%u,\"buffer_count\":%u,\"swap_effect\":%u,\"windowed\":%u},"
    "\"source\":{\"width\":%u,\"height\":%u,\"format\":%u,\"samples\":%u,"
    "\"png\":\"present-source.png\",\"png_ok\":%s,\"min\":%.9g,\"max\":%.9g},"
    "\"trailing_state_calls\":[",
    (unsigned long long)s.frame, (unsigned long long)s.draw, interval, flags,
    (unsigned)desc_hr, (unsigned)buffer_hr,
    desc.BufferDesc.Width, desc.BufferDesc.Height, (unsigned)desc.BufferDesc.Format,
    desc.SampleDesc.Count, desc.SampleDesc.Quality, desc.BufferCount,
    (unsigned)desc.SwapEffect, (unsigned)desc.Windowed,
    texture.Width, texture.Height, (unsigned)texture.Format, texture.SampleDesc.Count,
    image.ok ? "true" : "false", image.minimum, image.maximum);
  for (size_t i = 0; i < s.calls.size(); ++i)
    std::fprintf(out, "%s%s", i ? "," : "", s.calls[i].c_str());
  std::fprintf(out, "],\"limits\":\"before native Present; legacy swapchain description; "
                    "no colorspace query, compute resource readback or concurrent CPU oracle\"}\n");
  std::fclose(out);
}
}
