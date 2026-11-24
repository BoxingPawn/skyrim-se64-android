// Native D3D11 GPU clear/upload/copy/readback, not an original-game draw.
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>
#include <cstdlib>
#include <exception>
static_assert(sizeof(void*)==8 && sizeof(HRESULT)==4 && sizeof(DWORD)==4);
static_assert(sizeof(D3D11_TEXTURE2D_DESC)==44 && sizeof(D3D11_MAPPED_SUBRESOURCE)==16);
static int failure(const char*stage,HRESULT hr){std::fprintf(stderr,"SE64 D3D11 stage=%s HRESULT=%08x\n",stage,(unsigned)hr);return 2;}
int main(int argc,char**argv){
 if(argc!=2)return 2;
 ID3D11Device*device=nullptr;ID3D11DeviceContext*context=nullptr;D3D_FEATURE_LEVEL request=D3D_FEATURE_LEVEL_11_0,actual{};
 HRESULT hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,&request,1,D3D11_SDK_VERSION,&device,&actual,&context);
 if(FAILED(hr)||!device||!context)return failure("CreateDevice11_0",hr);
 IDXGIDevice*dxgi=nullptr;IDXGIAdapter*adapter=nullptr;DXGI_ADAPTER_DESC adapter_desc{};
 if(FAILED(hr=device->QueryInterface(__uuidof(IDXGIDevice),(void**)&dxgi))||FAILED(hr=dxgi->GetAdapter(&adapter))||FAILED(hr=adapter->GetDesc(&adapter_desc)))return failure("Adapter",hr);
 if(adapter_desc.VendorId!=0x5143)return failure("expected_Qualcomm_hardware_not_software",E_FAIL);
 char gpu[129]={0};for(unsigned i=0;i<128&&adapter_desc.Description[i];++i)gpu[i]=adapter_desc.Description[i]<128?(char)adapter_desc.Description[i]:'?';
 const char* profile=std::getenv("SE64_D3D11_SINGLE_VIEWPORT_PROBE");bool single_profile=profile&&!std::strcmp(profile,"1"),multiple_rejected=false;
 D3D11_VIEWPORT viewport{0,0,64,64,0,1};context->RSSetViewports(1,&viewport);
 if(single_profile){D3D11_VIEWPORT pair[]={viewport,viewport};try{context->RSSetViewports(2,pair);}catch(...){multiple_rejected=true;}if(!multiple_rejected)return failure("multiple_viewport_guard",E_FAIL);}
 D3D11_TEXTURE2D_DESC desc{};desc.Width=64;desc.Height=64;desc.MipLevels=1;desc.ArraySize=1;desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_RENDER_TARGET;
 ID3D11Texture2D*texture=nullptr;ID3D11RenderTargetView*view=nullptr;
 if(FAILED(hr=device->CreateTexture2D(&desc,nullptr,&texture))||FAILED(hr=device->CreateRenderTargetView(texture,nullptr,&view)))return failure("RenderTexture",hr);
 float background[]={0.125f,0.25f,0.5f,1.f};context->ClearRenderTargetView(view,background);
 for(unsigned pass=0;pass<2;++pass){unsigned left=pass?28:5,top=pass?20:9,right=pass?52:45,bottom=pass?44:55,width=right-left,height=bottom-top;uint8_t color[4]={(uint8_t)(pass?255:191),(uint8_t)(pass?191:32),(uint8_t)(pass?64:32),255};std::vector<uint8_t>pixels(width*height*4);for(size_t i=0;i<pixels.size();i+=4)std::memcpy(pixels.data()+i,color,4);D3D11_BOX box{left,top,0,right,bottom,1};context->UpdateSubresource(texture,0,&box,pixels.data(),width*4,0);}
 desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ID3D11Texture2D*staging=nullptr;
 if(FAILED(hr=device->CreateTexture2D(&desc,nullptr,&staging)))return failure("Staging",hr);context->CopyResource(staging,texture);D3D11_MAPPED_SUBRESOURCE map{};
 if(FAILED(hr=context->Map(staging,0,D3D11_MAP_READ,0,&map))||!map.pData||map.RowPitch<256)return failure("GPU_readback",hr);
 std::vector<uint8_t>rgba(64*64*4);unsigned max_error=0;
 for(unsigned y=0;y<64;++y){std::memcpy(rgba.data()+y*256,(const uint8_t*)map.pData+y*map.RowPitch,256);for(unsigned x=0;x<64;++x){uint8_t expected[4]={32,64,128,255};if(x>=5&&x<45&&y>=9&&y<55){expected[0]=191;expected[1]=32;expected[2]=32;}if(x>=28&&x<52&&y>=20&&y<44){expected[0]=255;expected[1]=191;expected[2]=64;}for(unsigned c=0;c<4;++c)max_error=std::max(max_error,(unsigned)std::abs((int)rgba[(y*64+x)*4+c]-expected[c]));}}
 context->Unmap(staging,0);FILE*out=std::fopen(argv[1],"wb");if(!out||std::fwrite(rgba.data(),1,rgba.size(),out)!=rgba.size()||std::fclose(out))return 3;
 staging->Release();view->Release();texture->Release();context->Release();device->Release();adapter->Release();dxgi->Release();
 std::printf("{\"passed\":%s,\"nominal_feature_level\":%u,\"full_D3D11_11_0_conformance\":false,\"single_viewport_test_profile\":%s,\"multiple_viewport_guard_verified\":%s,\"GPU\":\"%s\",\"vendor\":20803,\"width\":64,\"height\":64,\"max_channel_error\":%u,\"native_ARM64_D3D11_GPU_clear_upload_copy_readback\":true,\"not_original_game_shader_draw_or_window\":true}\n",max_error<=1?"true":"false",(unsigned)actual,single_profile?"true":"false",multiple_rejected?"true":"false",gpu,max_error);
 return max_error<=1?0:4;
}
