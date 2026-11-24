#pragma once

#include <d3d11.h>
#include <dxgi.h>
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <new>
#include <thread>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "frame_shm.h"
extern "C" int se_d3d11_framecopy4_enabled64(void) __attribute__((weak)); /* bridgefast2: defined in guest_bridge_api.cpp; absent (contracts) = off */
#include "../app_lifecycle64.h"

/* A small IDXGISwapChain implementation for the declared headless profile.
 * It owns an ordinary D3D11 render-target texture and never creates a surface. */
class Se64OffscreenSwapChain final : public IDXGISwapChain {
  ULONG refs_ = 1;
  SeAppLifecycleReader64 lifecycle_{};
  ID3D11Device* device_ = nullptr;
  ID3D11DeviceContext* context_ = nullptr;
  ID3D11Texture2D* buffer_ = nullptr;
  static constexpr unsigned frame_readback_slots = 3;
  struct FrameReadback {
    ID3D11Texture2D* texture = nullptr;
    ID3D11Query* ready = nullptr;
    uint64_t frame_no = 0;
    bool pending = false;
  } frame_readbacks_[frame_readback_slots];
  unsigned next_frame_readback_ = 0;
  UINT frame_readback_width_ = 0, frame_readback_height_ = 0;
  DXGI_FORMAT frame_readback_format_ = DXGI_FORMAT_UNKNOWN;
  int frame_fd_ = -1;
  void* frame_map_ = MAP_FAILED;
  size_t frame_map_size_ = 0;
  Se64FrameShmHeader* frame_header_ = nullptr;
  uint32_t frame_shm_width_ = 0, frame_shm_height_ = 0;
  DXGI_SWAP_CHAIN_DESC desc_{};
  uint64_t presents_ = 0;
  uint32_t png_every_ = 0;
  bool png_every_parsed_ = false;
  /* Asynchronous SE64_FRAME_PNG_EVERY capture (SE64_FRAME_PNG_ASYNC, default
   * 1; 0 keeps the old synchronous write_png()). Present only queues a GPU
   * copy into a staging ring; a later Present retires the oldest finished
   * copy with GetData(D3D11_ASYNC_GETDATA_DONOTFLUSH) +
   * Map(D3D11_MAP_FLAG_DO_NOT_WAIT) so the guest turn never blocks on the
   * GPU, and a dedicated host encoder thread does the CPU encode + file
   * write. The old synchronous path returned E_FAIL from Present when the
   * write failed; the async path treats capture failures as diagnostics
   * (stderr trace, frame dropped) and keeps returning S_OK. PNG bytes for a
   * given frame are identical to the synchronous path: same pixels, same
   * filter layout, same shared png_store_write() encoder. */
  static constexpr unsigned png_capture_slots = 4;
  struct PngCapture {
    ID3D11Texture2D* texture = nullptr;
    ID3D11Query* ready = nullptr;
    uint64_t frame_no = 0;
    UINT width = 0, height = 0;
    bool pending = false;
  } png_captures_[png_capture_slots];
  unsigned next_png_capture_ = 0;
  UINT png_capture_width_ = 0, png_capture_height_ = 0;
  DXGI_FORMAT png_capture_format_ = DXGI_FORMAT_UNKNOWN;
  unsigned png_pending_ = 0;
  bool png_async_ = true;
  bool png_async_parsed_ = false;
  struct PngJob { uint64_t frame_no; uint32_t width, height, raw_size; uint8_t* raw; };
  std::mutex png_jobs_mutex_;
  std::condition_variable png_jobs_cv_;
  std::deque<PngJob> png_jobs_;
  std::thread png_encoder_;
  bool png_encoder_started_ = false;
  bool png_encoder_stop_ = false;
  HRESULT init_status_ = S_OK;

  HRESULT make_buffer(UINT width, UINT height, DXGI_FORMAT format) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = width; d.Height = height; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = format; d.SampleDesc = desc_.SampleDesc; d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* replacement=nullptr;HRESULT hr=device_->CreateTexture2D(&d,nullptr,&replacement);
    if(FAILED(hr))return hr;if(!replacement)return E_FAIL;ID3D11Texture2D*old=buffer_;buffer_=replacement;if(old)old->Release();
    return hr;
  }

  static uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = UINT32_C(0xffffffff);
    while (n--) { c ^= *p++; for (unsigned k=0;k<8;++k) c=(c>>1)^(UINT32_C(0xedb88320)&(0-(c&1))); }
    return ~c;
  }
  static void be32(uint8_t* p, uint32_t v) { p[0]=v>>24;p[1]=v>>16;p[2]=v>>8;p[3]=v; }
  static bool write_chunk(FILE* f, const char type[4], const uint8_t* data, uint32_t n) {
    uint8_t head[8];be32(head,n);std::memcpy(head+4,type,4);
    if(std::fwrite(head,1,8,f)!=8||(n&&std::fwrite(data,1,n,f)!=n))return false;
    uint32_t c=crc32(head+4,4);if(n){
      // CRC over type+data without allocating a second image-sized buffer.
      uint32_t state=~c;for(uint32_t i=0;i<n;++i){state^=data[i];for(unsigned k=0;k<8;++k)state=(state>>1)^(UINT32_C(0xedb88320)&(0-(state&1)));}c=~state;
    }
    uint8_t tail[4];be32(tail,c);return std::fwrite(tail,1,4,f)==4;
  }
  /* Shared PNG encoder tail (stored-DEFLATE + Adler-32 + chunks). Byte
   * identity between the synchronous and asynchronous capture paths relies
   * on this single implementation over identical raw row data. */
  static bool png_store_write(const uint8_t* raw, uint32_t raw_size, uint32_t width, uint32_t height, uint64_t frame_no) {
    const uint32_t blocks=(raw_size+65534)/65535;
    const uint32_t zsize=2+raw_size+blocks*5+4;
    uint8_t* z=(uint8_t*)std::malloc(zsize);
    if(!z)return false;
    size_t at=0;z[at++]=0x78;z[at++]=0x01;uint32_t left=raw_size;size_t pos=0;
    while(left){uint16_t len=(uint16_t)std::min<uint32_t>(left,65535),inv=(uint16_t)~len;z[at++]=(left<=65535)?1:0;z[at++]=len;z[at++]=len>>8;z[at++]=inv;z[at++]=inv>>8;std::memcpy(z+at,raw+pos,len);at+=len;pos+=len;left-=len;}
    uint32_t a=1,b=0;for(uint32_t i=0;i<raw_size;++i){a=(a+raw[i])%65521;b=(b+a)%65521;}be32(z+at,(b<<16)|a);at+=4;
    char path[128];std::snprintf(path,sizeof(path),"se64-frame-%08llu.png",(unsigned long long)frame_no);
    FILE* out=std::fopen(path,"wb");if(!out){std::free(z);return false;}
    static const uint8_t sig[8]={137,80,78,71,13,10,26,10};uint8_t ihdr[13]{};be32(ihdr,width);be32(ihdr+4,height);ihdr[8]=8;ihdr[9]=6;
    bool ok=std::fwrite(sig,1,8,out)==8&&write_chunk(out,"IHDR",ihdr,13)&&write_chunk(out,"IDAT",z,(uint32_t)at)&&write_chunk(out,"IEND",nullptr,0);
    if(std::fclose(out))ok=false;std::free(z);return ok;
  }
  bool write_png() {
    DXGI_FORMAT f=desc_.BufferDesc.Format;
    if(f!=DXGI_FORMAT_R8G8B8A8_UNORM||!buffer_)return false;
    D3D11_TEXTURE2D_DESC d{};buffer_->GetDesc(&d);
    D3D11_TEXTURE2D_DESC s=d;s.Usage=D3D11_USAGE_STAGING;s.BindFlags=0;s.MiscFlags=0;s.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging=nullptr;if(FAILED(device_->CreateTexture2D(&s,nullptr,&staging))||!staging)return false;
    context_->CopyResource(staging,buffer_);D3D11_MAPPED_SUBRESOURCE m{};
    HRESULT hr=context_->Map(staging,0,D3D11_MAP_READ,0,&m);if(FAILED(hr)||!m.pData){staging->Release();return false;}
    const uint64_t raw_n=(uint64_t)(d.Width*4+1)*d.Height;
    if(raw_n>UINT32_MAX-65536){context_->Unmap(staging,0);staging->Release();return false;}
    // Use a single stored DEFLATE block per 64KiB chunk; this keeps PNG output
    // dependency-free for both HOST and Android builds.
    const uint32_t raw_size=(uint32_t)raw_n;
    uint8_t* raw=(uint8_t*)std::malloc(raw_size);
    if(!raw){context_->Unmap(staging,0);staging->Release();return false;}
    for(UINT y=0;y<d.Height;++y){uint8_t* row=raw+(uint64_t)y*(d.Width*4+1);row[0]=0;const uint8_t* src=(const uint8_t*)m.pData+(size_t)y*m.RowPitch;std::memcpy(row+1,src,(size_t)d.Width*4);}
    context_->Unmap(staging,0);staging->Release();
    bool ok=png_store_write(raw,raw_size,d.Width,d.Height,presents_);
    std::free(raw);return ok;
  }

  bool open_frame_shm(UINT source_width, UINT source_height) {
    if (frame_map_ != MAP_FAILED && frame_shm_width_ == (source_width+1)/2 && frame_shm_height_ == (source_height+1)/2) return true;
    if (frame_map_ != MAP_FAILED) { munmap(frame_map_,frame_map_size_);frame_map_=MAP_FAILED;frame_header_=nullptr; }
    if (frame_fd_ >= 0) { close(frame_fd_);frame_fd_=-1; }
    const char* path=std::getenv("SE64_FRAME_SHM");
    if (!path || !*path) return false;
    uint32_t w=(source_width+1)/2,h=(source_height+1)/2;
    uint64_t bytes=se64_frame_shm_size(w,h);
    if (!w || !h || bytes>SIZE_MAX || bytes>(UINT64_C(1)<<31)) return false;
    int fd=open(path,O_RDWR|O_CREAT|O_CLOEXEC,0600);
    if(fd<0)return false;
    if(ftruncate(fd,(off_t)bytes)!=0){close(fd);return false;}
    void*map=mmap(nullptr,(size_t)bytes,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if(map==MAP_FAILED){close(fd);return false;}
    std::memset(map,0,(size_t)bytes);
    auto*header=(Se64FrameShmHeader*)map;
    header->version=SE64_FRAME_SHM_VERSION;
    header->width=w;header->height=h;header->stride=w*4;header->slots=SE64_FRAME_SHM_SLOTS;
    header->frame_bytes=(uint64_t)w*h*4;header->data_offset=SE64_FRAME_SHM_HEADER_BYTES;
    header->slot_stride=SE64_FRAME_SHM_SLOT_HEADER_BYTES+header->frame_bytes;
    __atomic_store_n(&header->magic,SE64_FRAME_SHM_MAGIC,__ATOMIC_RELEASE);
    frame_fd_=fd;frame_map_=map;frame_map_size_=(size_t)bytes;frame_header_=header;
    frame_shm_width_=w;frame_shm_height_=h;
    return true;
  }

  bool publish_frame() {
    if(desc_.BufferDesc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||!buffer_)return false;
    D3D11_TEXTURE2D_DESC d{};buffer_->GetDesc(&d);
    if(!open_frame_shm(d.Width,d.Height))return false;
    auto reset_readbacks=[&]() {
      for(auto&slot:frame_readbacks_){if(slot.texture){slot.texture->Release();slot.texture=nullptr;}if(slot.ready){slot.ready->Release();slot.ready=nullptr;}slot.pending=false;}
      D3D11_TEXTURE2D_DESC staging_desc=d;staging_desc.Usage=D3D11_USAGE_STAGING;staging_desc.BindFlags=0;staging_desc.MiscFlags=0;staging_desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
      D3D11_QUERY_DESC query_desc{};query_desc.Query=D3D11_QUERY_EVENT;
      for(auto&slot:frame_readbacks_){HRESULT hr=device_->CreateTexture2D(&staging_desc,nullptr,&slot.texture);if(FAILED(hr)||!slot.texture)return false;hr=device_->CreateQuery(&query_desc,&slot.ready);if(FAILED(hr)||!slot.ready)return false;}
      frame_readback_width_=d.Width;frame_readback_height_=d.Height;frame_readback_format_=d.Format;next_frame_readback_=0;return true;
    };
    if(frame_readback_width_!=d.Width||frame_readback_height_!=d.Height||frame_readback_format_!=d.Format||!frame_readbacks_[0].texture){
      for(auto&slot:frame_readbacks_){if(slot.texture){slot.texture->Release();slot.texture=nullptr;}if(slot.ready){slot.ready->Release();slot.ready=nullptr;}slot.pending=false;}
      if(!reset_readbacks())return false;
    }

    /* Retire the oldest completed copy without waiting for the GPU. Present has
     * already flushed the previous frame, so the event query orders its copy. */
    static const bool trace_readback=[](){const char*v=std::getenv("SE64_FRAME_READBACK_TRACE");return v&&*v&&std::strcmp(v,"0");}();
    int oldest=-1;
    for(unsigned i=0;i<frame_readback_slots;++i)if(frame_readbacks_[i].pending&&(oldest<0||frame_readbacks_[i].frame_no<frame_readbacks_[oldest].frame_no))oldest=(int)i;
    if(oldest>=0){
      auto&done=frame_readbacks_[oldest];HRESULT ready=context_->GetData(done.ready,nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);if(trace_readback)std::fprintf(stderr,"frame_readback_query frame=%llu hr=0x%08x\n",(unsigned long long)done.frame_no,(unsigned)ready);
      if(ready==S_OK){D3D11_MAPPED_SUBRESOURCE m{};HRESULT hr=context_->Map(done.texture,0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
        if(trace_readback)std::fprintf(stderr,"frame_readback_map frame=%llu hr=0x%08x\n",(unsigned long long)done.frame_no,(unsigned)hr);
        if(hr==S_OK&&m.pData){unsigned shm_slot=(unsigned)(done.frame_no%SE64_FRAME_SHM_SLOTS);Se64FrameShmSlot*dst_slot=se64_frame_shm_slot(frame_map_,frame_header_,shm_slot);uint32_t seq=__atomic_load_n(&dst_slot->sequence,__ATOMIC_RELAXED);if(seq&1u)++seq;__atomic_store_n(&dst_slot->sequence,seq+1u,__ATOMIC_RELEASE);uint8_t*out=se64_frame_shm_pixels(dst_slot);bool copied=se64_frame_shm_downsample2_rgba8((const uint8_t*)m.pData,d.Width,d.Height,m.RowPitch,out,(size_t)frame_header_->frame_bytes);context_->Unmap(done.texture,0);if(!copied)__atomic_store_n(&dst_slot->frame_no,UINT64_C(0),__ATOMIC_RELAXED);else __atomic_store_n(&dst_slot->frame_no,done.frame_no,__ATOMIC_RELAXED);__atomic_store_n(&dst_slot->sequence,seq+2u,__ATOMIC_RELEASE);done.pending=false;}
        else if(hr!=DXGI_ERROR_WAS_STILL_DRAWING)return false;
      } else if(ready!=S_FALSE)return false;
    }

    /* A full ring drops this diagnostic frame instead of stalling the original
     * renderer. The next Present can reuse a slot as soon as its query retires. */
    /* R21 se64-opus-bridgefast2 (SEPARATE run-dir switch se64.framecopy4 - NOT implied by
     * se64.bridgefast2, because the frame ring is ALSO the Se64FrameView display path when the AHB
     * presenter is not attached): the copy (GPU CopyResource + the main-thread downsample when it
     * retires) is queued on every 4th Present only. The shm still carries complete, correctly
     * numbered frames (frame_no = the Present count of the copied frame); a reader sees a new one at
     * most 3 Presents later. Off/absent: every Present, unchanged. Resolved once per process. */
    if((presents_&3u)&&&se_d3d11_framecopy4_enabled64&&se_d3d11_framecopy4_enabled64())return true;
    int free_slot=-1;for(unsigned n=0;n<frame_readback_slots;++n){unsigned i=(next_frame_readback_+n)%frame_readback_slots;if(!frame_readbacks_[i].pending){free_slot=(int)i;break;}}
    if(free_slot>=0){auto&queued=frame_readbacks_[free_slot];context_->CopyResource(queued.texture,buffer_);context_->End(queued.ready);queued.frame_no=presents_;queued.pending=true;next_frame_readback_=(unsigned)(free_slot+1)%frame_readback_slots;if(trace_readback)std::fprintf(stderr,"frame_readback_queue frame=%llu slot=%d\n",(unsigned long long)queued.frame_no,free_slot);}else if(trace_readback)std::fprintf(stderr,"frame_readback_drop frame=%llu ring_full=1\n",(unsigned long long)presents_);
    return true;
  }

  static bool png_trace_enabled() {
    static const bool on=[](){const char* v=std::getenv("SE64_FRAME_PNG_TRACE");return v&&*v&&std::strcmp(v,"0");}();
    return on;
  }

  /* Encoder thread body: drains queued raw frames through the shared
   * png_store_write(). It never touches D3D11/COM objects, so it can run
   * concurrently with the guest turn. */
  void png_encode_loop() {
    for(;;) {
      PngJob job{};
      {
        std::unique_lock<std::mutex> lock(png_jobs_mutex_);
        while(png_jobs_.empty()&&!png_encoder_stop_)png_jobs_cv_.wait(lock);
        if(png_jobs_.empty())return;
        job=png_jobs_.front();png_jobs_.pop_front();
      }
      if(!png_store_write(job.raw,job.raw_size,job.width,job.height,job.frame_no)&&png_trace_enabled())
        std::fprintf(stderr,"png_encode_fail frame=%llu\n",(unsigned long long)job.frame_no);
      std::free(job.raw);
    }
  }

  void png_push_job(uint8_t* raw, uint32_t raw_size, uint32_t width, uint32_t height, uint64_t frame_no) {
    if(!png_encoder_started_) {
      try { png_encoder_=std::thread([this]{png_encode_loop();}); png_encoder_started_=true; }
      catch(...) {
        /* Thread creation failed: encode inline so the frame is not lost. */
        if(!png_store_write(raw,raw_size,width,height,frame_no)&&png_trace_enabled())
          std::fprintf(stderr,"png_encode_fail frame=%llu\n",(unsigned long long)frame_no);
        std::free(raw);
        return;
      }
    }
    {
      std::lock_guard<std::mutex> lock(png_jobs_mutex_);
      png_jobs_.push_back(PngJob{frame_no,width,height,raw_size,raw});
    }
    png_jobs_cv_.notify_one();
  }

  /* Rebuild the PNG staging ring after a buffer change; pending captures of
   * the old geometry are dropped (traced) rather than mis-mapped. */
  bool png_reset_captures(const D3D11_TEXTURE2D_DESC& d) {
    for(auto&slot:png_captures_){if(slot.texture){slot.texture->Release();slot.texture=nullptr;}if(slot.ready){slot.ready->Release();slot.ready=nullptr;}if(slot.pending){slot.pending=false;if(png_trace_enabled())std::fprintf(stderr,"png_capture_drop_resize frame=%llu\n",(unsigned long long)slot.frame_no);}}
    png_pending_=0;
    D3D11_TEXTURE2D_DESC staging_desc=d;staging_desc.Usage=D3D11_USAGE_STAGING;staging_desc.BindFlags=0;staging_desc.MiscFlags=0;staging_desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    D3D11_QUERY_DESC query_desc{};query_desc.Query=D3D11_QUERY_EVENT;
    for(auto&slot:png_captures_){HRESULT hr=device_->CreateTexture2D(&staging_desc,nullptr,&slot.texture);if(FAILED(hr)||!slot.texture)return false;hr=device_->CreateQuery(&query_desc,&slot.ready);if(FAILED(hr)||!slot.ready)return false;}
    png_capture_width_=d.Width;png_capture_height_=d.Height;png_capture_format_=d.Format;next_png_capture_=0;
    return true;
  }

  /* Queue the current back buffer into a free staging slot. GPU-side only:
   * CopyResource + event query, no Map, no wait. A full ring drops this
   * diagnostic frame instead of stalling the guest. */
  void png_queue_capture() {
    D3D11_TEXTURE2D_DESC d{};buffer_->GetDesc(&d);
    if(!png_captures_[0].texture||png_capture_width_!=d.Width||png_capture_height_!=d.Height||png_capture_format_!=d.Format) {
      if(!png_reset_captures(d))return;
    }
    int free_slot=-1;for(unsigned n=0;n<png_capture_slots;++n){unsigned i=(next_png_capture_+n)%png_capture_slots;if(!png_captures_[i].pending){free_slot=(int)i;break;}}
    if(free_slot<0) { if(png_trace_enabled())std::fprintf(stderr,"png_capture_drop frame=%llu ring_full=1\n",(unsigned long long)presents_); return; }
    auto&queued=png_captures_[free_slot];
    context_->CopyResource(queued.texture,buffer_);
    context_->End(queued.ready);
    queued.frame_no=presents_;queued.width=d.Width;queued.height=d.Height;queued.pending=true;++png_pending_;
    next_png_capture_=(unsigned)(free_slot+1)%png_capture_slots;
    if(png_trace_enabled())std::fprintf(stderr,"png_capture_queue frame=%llu slot=%d\n",(unsigned long long)queued.frame_no,free_slot);
  }

  /* Retire the oldest pending capture. Non-blocking mode polls the event
   * query and maps with DO_NOT_WAIT, so the guest turn never sleeps on the
   * GPU; on D3D11 the copy is already ordered by the previous Present's
   * Flush. Returns 0 = nothing pending, 1 = one capture retired or
   * dropped, 2 = oldest not ready yet (non-blocking only). Blocking mode
   * (destructor drain only) maps without the flag and always completes. */
  int png_retire_one(bool blocking) {
    int oldest=-1;
    for(unsigned i=0;i<png_capture_slots;++i)if(png_captures_[i].pending&&(oldest<0||png_captures_[i].frame_no<png_captures_[oldest].frame_no))oldest=(int)i;
    if(oldest<0)return 0;
    PngCapture&done=png_captures_[oldest];
    if(!blocking) {
      HRESULT ready=context_->GetData(done.ready,nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if(ready==S_FALSE)return 2;
      if(ready!=S_OK) { done.pending=false;--png_pending_;if(png_trace_enabled())std::fprintf(stderr,"png_capture_drop frame=%llu getdata_hr=0x%08x\n",(unsigned long long)done.frame_no,(unsigned)ready);return 1; }
    }
    D3D11_MAPPED_SUBRESOURCE m{};
    HRESULT hr=context_->Map(done.texture,0,D3D11_MAP_READ,blocking?0:D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
    if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return blocking?1:2;
    if(FAILED(hr)||!m.pData) { done.pending=false;--png_pending_;if(png_trace_enabled())std::fprintf(stderr,"png_capture_drop frame=%llu map_hr=0x%08x\n",(unsigned long long)done.frame_no,(unsigned)hr);return 1; }
    const uint64_t raw_n=(uint64_t)(done.width*4+1)*done.height;
    uint8_t* raw=nullptr;
    if(raw_n<=UINT32_MAX-65536) {
      raw=(uint8_t*)std::malloc((size_t)raw_n);
      if(raw) {
        /* Same filter-0 row layout as the synchronous write_png(); kept as a
         * separate transcription so the async path is independently
         * mutable for contract mutants. */
        for(UINT y=0;y<done.height;++y){uint8_t* cap_row=raw+(uint64_t)y*(done.width*4+1);cap_row[0]=0;const uint8_t* cap_src=(const uint8_t*)m.pData+(size_t)y*m.RowPitch;std::memcpy(cap_row+1,cap_src,(size_t)done.width*4);}
      }
    }
    context_->Unmap(done.texture,0);
    done.pending=false;--png_pending_;
    if(!raw) { if(png_trace_enabled())std::fprintf(stderr,"png_capture_drop frame=%llu no_memory\n",(unsigned long long)done.frame_no);return 1; }
    png_push_job(raw,(uint32_t)raw_n,done.width,done.height,done.frame_no);
    return 1;
  }

  void png_stop_encoder() {
    {
      std::lock_guard<std::mutex> lock(png_jobs_mutex_);
      png_encoder_stop_=true;
    }
    png_jobs_cv_.notify_all();
    if(png_encoder_.joinable())png_encoder_.join();
  }

public:
  Se64OffscreenSwapChain(ID3D11Device* d, ID3D11DeviceContext* c, const DXGI_SWAP_CHAIN_DESC& desc)
    : device_(d), context_(c), desc_(desc) {
    device_->AddRef(); context_->AddRef();
    init_status_=make_buffer(desc_.BufferDesc.Width,desc_.BufferDesc.Height,desc_.BufferDesc.Format);
  }
  HRESULT status() const { return init_status_; }
  ~Se64OffscreenSwapChain() {
    /* Teardown only: finish pending async captures with a blocking drain
     * (the guest is done, so waiting is safe here and never was on its
     * turn), then join the encoder after it writes every queued frame. */
    if(png_pending_) {
      while(png_pending_&&png_retire_one(true)==1){}
    }
    se_app_lifecycle_close64(&lifecycle_);
    png_stop_encoder();
    for(auto&slot:png_captures_){if(slot.texture)slot.texture->Release();if(slot.ready)slot.ready->Release();}
    for(auto&slot:frame_readbacks_){if(slot.texture)slot.texture->Release();if(slot.ready)slot.ready->Release();}if(frame_map_!=MAP_FAILED)munmap(frame_map_,frame_map_size_);if(frame_fd_>=0)close(frame_fd_);if(buffer_)buffer_->Release();if(context_)context_->Release();if(device_)device_->Release(); }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if(!out)return E_POINTER;*out=nullptr;
    if(iid==__uuidof(IUnknown)||iid==__uuidof(IDXGIObject)||iid==__uuidof(IDXGIDeviceSubObject)||iid==__uuidof(IDXGISwapChain)){*out=static_cast<IDXGISwapChain*>(this);AddRef();return S_OK;}
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override { ULONG n=--refs_;if(!n)delete this;return n; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT*,void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID,void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid,void** out) override { return device_->QueryInterface(iid,out); }
  HRESULT STDMETHODCALLTYPE Present(UINT,UINT) override {
    /* Production Android uses this surface-free swapchain. Losing the SDL
     * input/Java display surface must not destroy its native buffer or COM
     * identity. Only output readback/publication is suppressed. Flush and
     * original guest rendering/Present counting retain their old semantics. */
    if(se_app_lifecycle_open64(&lifecycle_)<0)return E_FAIL;
    uint32_t lifecycle=0;if(se_app_lifecycle_read64(&lifecycle_,&lifecycle)<0)return E_FAIL;
    context_->Flush();++presents_;
    if(!se_app_lifecycle_active_word64(lifecycle))return S_OK;
    /* SE64_FRAME_PNG_EVERY is a run-start setting: parse it once instead of
     * calling getenv+strtoul on every Present (measured 23-28 ns per Present).
     * 0 = unset/invalid (never write), parsed on the first Present. */
    if(!png_every_parsed_){png_every_parsed_=true;const char*value=std::getenv("SE64_FRAME_PNG_EVERY");
      if(value&&*value){char*end=nullptr;unsigned long n=std::strtoul(value,&end,10);if(end&&!*end&&n)png_every_=(uint32_t)n;}
      /* SE64_FRAME_PNG_ASYNC selects the capture mode the same way: default
       * 1 = asynchronous staging ring + encoder thread (Present never
       * blocks the guest turn on the readback or the encode), 0 = the old
       * synchronous write_png() including its E_FAIL-on-write-failure. */
      png_async_=!(std::getenv("SE64_FRAME_PNG_ASYNC")&&*std::getenv("SE64_FRAME_PNG_ASYNC")&&!std::strcmp(std::getenv("SE64_FRAME_PNG_ASYNC"),"0"));png_async_parsed_=true;}
    if(std::getenv("SE64_FRAME_SHM")&&*std::getenv("SE64_FRAME_SHM")&&!publish_frame())return E_FAIL;
    if(png_every_&&presents_%png_every_==0){
      if(png_async_){
        /* Retire every already-finished copy (event-query poll +
         * DO_NOT_WAIT Map only, never a sleep) before queueing the new
         * capture; the CPU encode + file write happen on the encoder
         * thread. Capture failures are traced and dropped, not guest errors. */
        while(png_pending_&&png_retire_one(false)==1){}
        png_queue_capture();
      } else if(!write_png())return E_FAIL;
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index,REFIID iid,void** out) override {
    if(!out)return E_POINTER;*out=nullptr;if(index)return DXGI_ERROR_INVALID_CALL;
    return buffer_->QueryInterface(iid,out);
  }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL fullscreen,IDXGIOutput*) override { return fullscreen?DXGI_ERROR_NOT_CURRENTLY_AVAILABLE:S_OK; }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* fullscreen,IDXGIOutput** target) override {
    if(fullscreen)*fullscreen=FALSE;if(target)*target=nullptr;return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* out) override { if(!out)return E_INVALIDARG;*out=desc_;return S_OK; }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count,UINT width,UINT height,DXGI_FORMAT format,UINT flags) override {
    if(flags)return DXGI_ERROR_INVALID_CALL;DXGI_SWAP_CHAIN_DESC old=desc_;if(width)desc_.BufferDesc.Width=width;if(height)desc_.BufferDesc.Height=height;if(format!=DXGI_FORMAT_UNKNOWN)desc_.BufferDesc.Format=format;if(count)desc_.BufferCount=count;
    HRESULT hr=make_buffer(desc_.BufferDesc.Width,desc_.BufferDesc.Height,desc_.BufferDesc.Format);if(FAILED(hr))desc_=old;return hr;
  }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** out) override { if(out)*out=nullptr;return DXGI_ERROR_NOT_FOUND; }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return DXGI_ERROR_FRAME_STATISTICS_DISJOINT; }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* out) override { if(!out)return E_INVALIDARG;*out=(UINT)presents_;return S_OK; }
};
