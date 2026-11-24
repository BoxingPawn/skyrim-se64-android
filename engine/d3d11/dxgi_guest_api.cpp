#include "dxgi_guest_api.h"
#include "../abi.h"
#include "../display_modes64.h"
#include <dxgi.h>
#include <new>
#include <cstring>
#include <cstdio>
/* IDXGIFactory/IUnknown bootstrap, one adapter and one output proxy. Other adapter/swapchain operations
 * remain explicit stops until observed and marshalled. No native pointer is
 * ever put into guest storage. An explicit headless desktop can own a logical
 * output when the backend reports none; its adapter pin is real native COM.
 * The embedding process holds its execution gate. */
struct SeDxgiGuestProvider {
 struct Object{IUnknown*native=nullptr;uint32_t references=0;};
 Object objects[4];uint64_t base,guest_window=0;void*native_window=nullptr;
 bool logical_output_enabled=false,logical_output_live=false;IUnknown*logical_output_parent=nullptr;
 static constexpr uint64_t thunks=UINT64_C(0x7006000000);
 explicit SeDxgiGuestProvider(uint64_t address):base(address){}
 ~SeDxgiGuestProvider(){
  for(unsigned kind=0;kind<4;++kind)while(objects[kind].references){
   if(kind==3&&logical_output_live)release_logical_output();
   else{--objects[kind].references;objects[kind].native->Release();}
  }
 }
 uint32_t release_logical_output(){
  uint32_t left=--objects[3].references;
  if(!left){IUnknown*parent=logical_output_parent;logical_output_parent=nullptr;logical_output_live=false;objects[3].native=nullptr;parent->Release();}
  return left;
 }
 uint64_t proxy(unsigned kind)const{return base+0x8000+kind*16;}
 uint64_t table(unsigned kind)const{return base+kind*0x1000;}
 bool live()const{for(const auto&o:objects)if(o.references)return true;return false;}
 static unsigned slots(unsigned kind){return kind==0?12:(kind==2?10:(kind==3?19:3));}
 static int stop(SeCpu*c){return c->error=SE_TARGET;}
 static int finish(SeCpu*c,uint32_t value){c->r[0]=value;c->rip=se_load(c,c->r[4],8);if(!c->error)c->r[4]+=8;return c->error;}
 int initialize(SeCpu*c){
  if(live()||!base||(base&0xffff)||base>UINT64_MAX-0x10000)return stop(c);
  uint8_t*memory=se_ptr(c,base,0x10000,1);if(!memory)return c->error;std::memset(memory,0,0x10000);
  for(unsigned kind=0;kind<4;++kind){for(unsigned slot=0;slot<slots(kind);++slot)se_store(c,table(kind)+slot*8,thunks+(kind*256+slot)*16,8);se_store(c,proxy(kind),table(kind),8);}
  return c->error;
 }
 int create(SeCpu*c){
  uint8_t*raw=se_ptr(c,se_winarg(c,0),16,0);uint64_t output=se_winarg(c,1);
  if(c->error)return c->error;
  GUID iid;std::memcpy(&iid,raw,16);
  const GUID expected=__uuidof(IDXGIFactory);
  if(live()||std::memcmp(&iid,&expected,16)||!output)return stop(c);
  if(!se_ptr(c,output,8,1)||!se_ptr(c,c->r[4],8,0))return c->error;
  IDXGIFactory*factory=nullptr;HRESULT hr=CreateDXGIFactory(iid,reinterpret_cast<void**>(&factory));
  if(FAILED(hr)){if(factory)factory->Release();se_store(c,output,0,8);return finish(c,(uint32_t)hr);}
  if(!factory)return stop(c);objects[0]={factory,1};se_store(c,output,proxy(0),8);return finish(c,(uint32_t)hr);
 }
 int dispatch(SeCpu*c,uint64_t target){
  if(target<thunks||target-thunks>=4*256*16||(target-thunks)%16)return stop(c);
  uint64_t number=(target-thunks)/16;unsigned kind=(unsigned)(number/256),slot=(unsigned)(number%256);
  if(kind>3||slot>=slots(kind)||!objects[kind].references||se_winarg(c,0)!=proxy(kind)||se_load(c,proxy(kind),8)!=table(kind))return c->error?c->error:stop(c);
  if(!se_ptr(c,c->r[4],8,0))return c->error;
  Object&o=objects[kind];
  if(kind==0&&slot==8){
   uint64_t window=se_winarg(c,1);uint32_t flags=(uint32_t)se_winarg(c,2);if(c->error)return c->error;
   /* Only the observed NO_WINDOW_CHANGES|NO_ALT_ENTER shape. The native
    * provider retains the association but ignores flags; SDL owns window
    * changes. General Windows shortcut/message policy is not proved here. */
   if(!native_window||window!=guest_window||flags!=3)return stop(c);
   HRESULT hr=static_cast<IDXGIFactory*>(o.native)->MakeWindowAssociation(static_cast<HWND>(native_window),flags);return finish(c,(uint32_t)hr);
  }
  if(kind==0&&slot==9){
   uint64_t output=se_winarg(c,1);if(c->error)return c->error;if(!output)return stop(c);if(!se_ptr(c,output,8,1))return c->error;
   HWND window=nullptr;HRESULT hr=static_cast<IDXGIFactory*>(o.native)->GetWindowAssociation(&window);
   if(FAILED(hr))return finish(c,(uint32_t)hr);
   if(window&&(!native_window||window!=native_window))return stop(c);
   se_store(c,output,window?guest_window:0,8);return finish(c,(uint32_t)hr);
  }
  if(kind==0&&slot==7){
   uint32_t index=(uint32_t)se_winarg(c,1);uint64_t output=se_winarg(c,2);if(c->error)return c->error;
   if(!output||objects[2].references)return stop(c);if(!se_ptr(c,output,8,1))return c->error;
   IDXGIAdapter*adapter=nullptr;HRESULT hr=static_cast<IDXGIFactory*>(o.native)->EnumAdapters(index,&adapter);
   if(FAILED(hr)){if(adapter)adapter->Release();se_store(c,output,0,8);return finish(c,(uint32_t)hr);}
   if(!adapter)return stop(c);objects[2]={adapter,1};se_store(c,output,proxy(2),8);return finish(c,(uint32_t)hr);
  }
  if(kind==2&&slot==7){
   uint32_t index=(uint32_t)se_winarg(c,1);uint64_t output=se_winarg(c,2);if(c->error)return c->error;
   if(!output)return stop(c);if(!se_ptr(c,output,8,1))return c->error;
   if(logical_output_live){
    if(index){se_store(c,output,0,8);return finish(c,(uint32_t)DXGI_ERROR_NOT_FOUND);}
    if(logical_output_parent!=o.native||objects[3].references==UINT32_MAX)return stop(c);
    ++objects[3].references;se_store(c,output,proxy(3),8);return finish(c,0);
   }
   if(objects[3].references)return stop(c);
   IDXGIOutput*display=nullptr;HRESULT hr=static_cast<IDXGIAdapter*>(o.native)->EnumOutputs(index,&display);
   /* The headless Windows desktop already has a declared monitor/mode
    * profile. Instantiate its owned output when the native backend has no
    * physical output. Other native failures retain their actual HRESULT. */
   if(hr==DXGI_ERROR_NOT_FOUND&&index==0&&logical_output_enabled){
    if(display)display->Release();logical_output_parent=o.native;logical_output_parent->AddRef();
    objects[3]={nullptr,1};logical_output_live=true;se_store(c,output,proxy(3),8);
    std::fprintf(stderr,"dxgi_logical_output64 index=0 declared_desktop=1920x1080 native_output_not_found=1 adapter_pin=1\n");
    return finish(c,0);
   }
   if(FAILED(hr)){if(display)display->Release();se_store(c,output,0,8);return finish(c,(uint32_t)hr);}
   if(!display)return stop(c);objects[3]={display,1};se_store(c,output,proxy(3),8);return finish(c,(uint32_t)hr);
  }
  if(kind==3&&logical_output_live&&slot<=2){
   if(slot==2)return finish(c,release_logical_output());
   if(slot==1){if(o.references==UINT32_MAX)return stop(c);return finish(c,++o.references);}
   uint8_t*raw=se_ptr(c,se_winarg(c,1),16,0);uint64_t output=se_winarg(c,2);if(c->error)return c->error;
   if(!output||!se_ptr(c,output,8,1))return c->error?c->error:stop(c);
   GUID iid;std::memcpy(&iid,raw,16);
   const GUID ids[]={__uuidof(IUnknown),__uuidof(IDXGIObject),__uuidof(IDXGIOutput)};
   bool supported=false;for(const GUID&id:ids)if(!std::memcmp(&iid,&id,16))supported=true;
   if(!supported){se_store(c,output,0,8);return finish(c,(uint32_t)E_NOINTERFACE);}
   if(o.references==UINT32_MAX)return stop(c);++o.references;se_store(c,output,proxy(3),8);return finish(c,0);
  }
  if(kind==3&&slot==7){ /* IDXGIOutput::GetDesc: declared 1920x1080 desktop */
   uint64_t desc=se_winarg(c,1);if(c->error)return c->error;
   if(!desc||!se_ptr(c,desc,96,1))return c->error?c->error:stop(c);
   int rc=se_display_write_output_desc64(c,desc,&se_display_1080p64);
   return rc?rc:finish(c,0);
  }
  if(kind==3&&slot==8){ /* IDXGIOutput::GetDisplayModeList: declared @60Hz ladder */
   uint32_t format=(uint32_t)se_winarg(c,1),flags=(uint32_t)se_winarg(c,2);
   uint64_t count=se_winarg(c,3),desc=se_winarg(c,4);if(c->error)return c->error;
   if(!count||flags>3||!se_ptr(c,count,4,1))return c->error?c->error:stop(c);
   uint32_t needed=format?se_display_1080p64.mode_count:0;
   if(desc&&!se_ptr(c,desc,(uint64_t)28*needed,1))return c->error?c->error:stop(c);
   uint32_t capacity=(uint32_t)se_load(c,count,4);
   if(!desc||capacity>=needed){
    if(desc)for(uint32_t i=0;i<needed;++i){int rc=se_display_write_mode_desc64(c,desc+28*i,&se_display_1080p64,i,format);if(rc)return rc;}
    se_store(c,count,needed,4);return c->error?c->error:finish(c,0);
   }
   se_store(c,count,needed,4);return c->error?c->error:finish(c,UINT32_C(0x887a0003)); /* DXGI_ERROR_MORE_DATA */
  }
  if(slot>2||(kind>=2&&slot==0))return stop(c);
  if(slot==1){if(o.references==UINT32_MAX)return stop(c);uint32_t count=o.native->AddRef();++o.references;return finish(c,count);}
  if(slot==2){uint32_t count=o.native->Release();--o.references;if(!o.references)o.native=nullptr;return finish(c,count);}
  uint8_t*raw=se_ptr(c,se_winarg(c,1),16,0);uint64_t output=se_winarg(c,2);if(c->error)return c->error;
  GUID iid;std::memcpy(&iid,raw,16);const GUID factory_iid=__uuidof(IDXGIFactory),unknown_iid=__uuidof(IUnknown);
  unsigned destination;if(!std::memcmp(&iid,&factory_iid,16))destination=0;else if(!std::memcmp(&iid,&unknown_iid,16))destination=1;else return stop(c);
  if(!output)return stop(c);if(!se_ptr(c,output,8,1))return c->error;
  void*returned=nullptr;HRESULT hr=o.native->QueryInterface(iid,&returned);
  if(FAILED(hr)){se_store(c,output,0,8);return finish(c,(uint32_t)hr);}if(!returned)return stop(c);
  IUnknown*pointer=static_cast<IUnknown*>(returned);Object&out=objects[destination];
  if(out.references&&(out.native!=pointer||out.references==UINT32_MAX)){pointer->Release();return stop(c);}
  out.native=pointer;++out.references;se_store(c,output,proxy(destination),8);return finish(c,(uint32_t)hr);
 }
};
extern "C" SeDxgiGuestProvider*se_dxgi_provider_new(uint64_t base){return new(std::nothrow)SeDxgiGuestProvider(base);}
extern "C" void se_dxgi_provider_destroy(SeDxgiGuestProvider*p){delete p;}
extern "C" int se_dxgi_provider_initialize(SeCpu*c,SeDxgiGuestProvider*p){return c&&p?p->initialize(c):SE_TARGET;}
extern "C" int se_dxgi_provider_bind_window(SeCpu*c,SeDxgiGuestProvider*p,uint64_t guest,void*native){
 if(!c)return SE_TARGET;if(c->error)return c->error;
 if(!p||!guest||!native||(p->guest_window&&(p->guest_window!=guest||p->native_window!=native)))return c->error=SE_TARGET;
 p->guest_window=guest;p->native_window=native;return 0;
}
extern "C" int se_dxgi_provider_headless_output(SeCpu*c,SeDxgiGuestProvider*p,uint32_t enabled){
 if(!c)return SE_TARGET;if(c->error)return c->error;
 if(!p||enabled>1||p->live())return c->error=SE_TARGET;
 p->logical_output_enabled=enabled!=0;return SE_OK;
}
extern "C" int se_dxgi_create_factory_import(SeCpu*c,SeDxgiGuestProvider*p){return c&&p?p->create(c):SE_TARGET;}
extern "C" int se_dxgi_guest_dispatch(SeCpu*c,SeDxgiGuestProvider*p,uint64_t thunk){return c&&p?p->dispatch(c,thunk):SE_TARGET;}
extern "C" void*se_dxgi_adapter_native(SeCpu*c,SeDxgiGuestProvider*p,uint64_t adapter){
 if(!c)return nullptr;
 if(!p||!p->objects[2].references||adapter!=p->proxy(2)||se_load(c,adapter,8)!=p->table(2)){c->error=SE_TARGET;return nullptr;}
 if(c->error)return nullptr;return static_cast<IDXGIAdapter*>(p->objects[2].native);
}
