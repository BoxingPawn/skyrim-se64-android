// Private, synchronous native upload snapshots. No guest pointer escapes.
#pragma once
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <sys/mman.h>
#include <utility>

class SeUploadStorage64 {
 uint8_t *data_=nullptr;
 size_t bytes_=0;
 bool mapped_=false;
public:
 static constexpr size_t mapping_threshold=65536;
 SeUploadStorage64()=default;
 SeUploadStorage64(const SeUploadStorage64&)=delete;
 SeUploadStorage64&operator=(const SeUploadStorage64&)=delete;
 SeUploadStorage64(SeUploadStorage64&&other)noexcept {swap(other);}
 SeUploadStorage64&operator=(SeUploadStorage64&&other)noexcept {
  if(this!=&other){reset();swap(other);}return *this;
 }
 ~SeUploadStorage64(){reset();}
 void swap(SeUploadStorage64&other)noexcept {
  std::swap(data_,other.data_);std::swap(bytes_,other.bytes_);std::swap(mapped_,other.mapped_);
 }
 void reset()noexcept {
  const int saved=errno;
  if(mapped_)::munmap(data_,bytes_);else delete[]data_;
  data_=nullptr;bytes_=0;mapped_=false;errno=saved;
 }
 // Anonymous mmap supplies lazy zero pages, including inter-row padding.
 // Only fully owned temporary copies use this path. Live Map windows, guest
 // arena/VM, shader bytecode and native GPU resources never use it.
 // mmap failure falls back to the prior allocator; an allocation failure
 // still reaches the caller's existing explicit stop. errno is not an output.
 bool allocate(size_t bytes,bool use_mapping,bool zero=true)noexcept {
  reset();if(!bytes)return false;
  const int saved=errno;
  if(use_mapping&&bytes>=mapping_threshold){
   void*p=::mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
   if(p!=MAP_FAILED){data_=static_cast<uint8_t*>(p);bytes_=bytes;mapped_=true;}
  }
  if(!data_){data_=new(std::nothrow)uint8_t[bytes];if(data_){bytes_=bytes;if(zero)std::memset(data_,0,bytes);}}
  errno=saved;return data_!=nullptr;
 }
 uint8_t*get()const noexcept{return data_;}
 explicit operator bool()const noexcept{return data_!=nullptr;}
 bool mapped()const noexcept{return mapped_;}
};

// Strict configuration: absence/empty/0 retain the existing allocation path.
// The Android file parser separately accepts only the literal 0 or 1.
static inline bool se_upload_mapping_option64(const char*value,bool&enabled){
 enabled=value&&value[0]=='1'&&!value[1];
 return !value||!value[0]||enabled||(value[0]=='0'&&!value[1]);
}
