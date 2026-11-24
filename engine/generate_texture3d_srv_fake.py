"""Synthetic recording SRV/Texture2D/Texture3D provider; no GPU payloads."""
from pathlib import Path
import argparse,runpy,sys
p=Path(__file__).parent
q=argparse.ArgumentParser(description=__doc__);q.add_argument('native_include');q.add_argument('output',type=Path);a=q.parse_args();sys.argv=[str(p/'generate_texture3d_fake.py'),a.native_include,str(a.output)];m=runpy.run_path(str(p/'generate_texture3d_fake.py'))['m']
m.FAKES.insert(0,('SeFakeTexture2D','ID3D11Texture2D',['IUnknown','ID3D11DeviceChild','ID3D11Resource','ID3D11Texture2D']))
m.FAKES.insert(0,('SeFakeSRV','ID3D11ShaderResourceView',['IUnknown','ID3D11DeviceChild','ID3D11View','ID3D11ShaderResourceView']))
m.PREAMBLE=m.PREAMBLE.replace('struct SeFakeTrace {','''struct SeFakeTrace {
 unsigned srv_calls=0,srv_alive=0,srv_releases=0,srv_qi=0,srv_device=0,srv_resource_calls=0,srv_desc_calls=0,texture2d_alive=0;
 HRESULT srv_hr=S_OK;bool srv_validate=false,srv_default=false,srv_success_null=false,srv_fail_object=false,srv_mutate=false,srv_wrong_return_dimension=false;
 uint8_t*srv_guest=nullptr;const void*srv_desc_source=nullptr;ID3D11Resource*srv_resource=nullptr;D3D11_RESOURCE_DIMENSION srv_parent_dimension{};D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
''')
m.BODIES[('SeFakeDevice','CreateTexture2D')]='''if(pInitialData){se_fake_reject("recorded2D initial data");return E_FAIL;}if(!ppTexture2D)return S_FALSE;
 auto*t=new SeFakeTexture2D();t->refs=1;t->parent=static_cast<ID3D11Device*>(se_fake_device_ptr);t->parent->AddRef();std::memcpy(&t->desc,pDesc,44);++se_fake.texture2d_alive;*ppTexture2D=t;return S_OK;'''
m.BODIES[('SeFakeTexture2D','Release')]='''ULONG n=--refs;if(!n){parent->Release();--se_fake.texture2d_alive;delete this;}return n;'''
m.BODIES[('SeFakeTexture2D','GetDevice')]='''if(!ppDevice){se_fake_reject("Texture2D GetDevice output");return;}parent->AddRef();*ppDevice=parent;'''
m.BODIES[('SeFakeTexture2D','GetType')]='''if(!pResourceDimension){se_fake_reject("Texture2D GetType output");return;}*pResourceDimension=D3D11_RESOURCE_DIMENSION_TEXTURE2D;'''
m.BODIES[('SeFakeTexture2D','GetDesc')]='''if(!pDesc){se_fake_reject("Texture2D GetDesc output");return;}std::memcpy(pDesc,&desc,44);'''
m.BODIES[('SeFakeDevice','CreateShaderResourceView')]='''++se_fake.srv_calls;se_fake.srv_validate=!ppSRView;se_fake.srv_default=!pDesc;se_fake.srv_resource=pResource;se_fake.srv_desc_source=pDesc;
 if(!pResource){se_fake_reject("SRV resource null");return E_FAIL;}pResource->GetType(&se_fake.srv_parent_dimension);
 if(se_fake.srv_mutate&&se_fake.srv_guest)se_fake.srv_guest[8]^=0xff;
 D3D11_SHADER_RESOURCE_VIEW_DESC owned{};if(pDesc)std::memcpy(&owned,pDesc,24);
 else if(se_fake.srv_parent_dimension==D3D11_RESOURCE_DIMENSION_TEXTURE3D){D3D11_TEXTURE3D_DESC rd{};static_cast<ID3D11Texture3D*>(pResource)->GetDesc(&rd);owned.Format=rd.Format;owned.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE3D;owned.Texture3D.MostDetailedMip=0;owned.Texture3D.MipLevels=rd.MipLevels;}
 else{D3D11_TEXTURE2D_DESC rd{};static_cast<ID3D11Texture2D*>(pResource)->GetDesc(&rd);owned.Format=rd.Format;owned.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;owned.Texture2D.MipLevels=rd.MipLevels;}
 std::memcpy(&se_fake.srv_desc,&owned,24);if(!ppSRView)return FAILED(se_fake.srv_hr)?se_fake.srv_hr:S_FALSE;*ppSRView=nullptr;
 if(se_fake.srv_success_null)return S_OK;if(FAILED(se_fake.srv_hr)&&!se_fake.srv_fail_object)return se_fake.srv_hr;
 auto*v=new SeFakeSRV();v->refs=1;v->parent=pResource;v->parent->AddRef();std::memcpy(&v->desc,&owned,24);++se_fake.srv_alive;*ppSRView=v;return se_fake.srv_hr;'''
m.BODIES[('SeFakeSRV','QueryInterface')]='''++se_fake.srv_qi;if(!ppvObject)return E_POINTER;*ppvObject=nullptr;const GUID ids[]={__uuidof(IUnknown),__uuidof(ID3D11DeviceChild),__uuidof(ID3D11View),__uuidof(ID3D11ShaderResourceView)};for(const auto&id:ids)if(!std::memcmp(&riid,&id,16)){*ppvObject=static_cast<ID3D11ShaderResourceView*>(this);++refs;return S_OK;}return E_NOINTERFACE;'''
m.BODIES[('SeFakeSRV','Release')]='''++se_fake.srv_releases;ULONG n=--refs;if(!n){parent->Release();--se_fake.srv_alive;delete this;}return n;'''
m.BODIES[('SeFakeSRV','GetDevice')]='''++se_fake.srv_device;parent->GetDevice(ppDevice);'''
m.BODIES[('SeFakeSRV','GetResource')]='''++se_fake.srv_resource_calls;if(!ppResource){se_fake_reject("SRV GetResource output");return;}parent->AddRef();*ppResource=parent;'''
m.BODIES[('SeFakeSRV','GetDesc')]='''++se_fake.srv_desc_calls;if(!pDesc){se_fake_reject("SRV GetDesc output");return;}std::memcpy(pDesc,&desc,24);if(desc.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE3D){uint32_t tail[2]={0xdeadbeef,0xbaadcafe};std::memcpy(reinterpret_cast<uint8_t*>(pDesc)+16,tail,8);}if(se_fake.srv_wrong_return_dimension)pDesc->ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;'''
sys.argv=[__file__,a.native_include,str(a.output)];assert m.main()==0;s=a.output.read_text()
for cls,iface in [('SeFakeVertexShader','ID3D11VertexShader'),('SeFakePixelShader','ID3D11PixelShader'),('SeFakeComputeShader','ID3D11ComputeShader')]:s=s.replace('struct '+cls+' final : public '+iface+' {','struct '+cls+' final : public '+iface+' {\n ID3D11Device*parent=nullptr;')
for cls,iface,desc in [('SeFakeTexture3D','ID3D11Texture3D','D3D11_TEXTURE3D_DESC'),('SeFakeTexture2D','ID3D11Texture2D','D3D11_TEXTURE2D_DESC')]:s=s.replace('struct '+cls+' final : public '+iface+' {','struct '+cls+' final : public '+iface+' {\n ID3D11Device*parent=nullptr;'+desc+' desc{};')
s=s.replace('struct SeFakeSRV final : public ID3D11ShaderResourceView {','struct SeFakeSRV final : public ID3D11ShaderResourceView {\n ID3D11Resource*parent=nullptr;D3D11_SHADER_RESOURCE_VIEW_DESC desc{};');a.output.write_text(s)
