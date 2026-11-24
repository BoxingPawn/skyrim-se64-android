"""Synthetic native UAV recording provider, extending existing SRV fakes."""
from pathlib import Path
import argparse,runpy,sys
p=Path(__file__).parent;q=argparse.ArgumentParser(description=__doc__);q.add_argument('native_include');q.add_argument('output',type=Path);a=q.parse_args();sys.argv=[str(p/'generate_texture3d_srv_fake.py'),a.native_include,str(a.output)];m=runpy.run_path(str(p/'generate_texture3d_srv_fake.py'))['m']
m.FAKES.insert(0,('SeFakeUAV','ID3D11UnorderedAccessView',['IUnknown','ID3D11DeviceChild','ID3D11View','ID3D11UnorderedAccessView']))
m.PREAMBLE=m.PREAMBLE.replace('struct SeFakeTrace {','''struct SeFakeTrace {
 unsigned uav_calls=0,uav_alive=0,uav_releases=0,uav_qi=0,uav_device=0,uav_resource_calls=0,uav_desc_calls=0;
 HRESULT uav_hr=S_OK;bool uav_validate=false,uav_default=false,uav_success_null=false,uav_fail_object=false,uav_mutate=false,uav_wrong_return_dimension=false;
 uint8_t*uav_guest=nullptr;const void*uav_desc_source=nullptr;IUnknown*last_uav=nullptr;ID3D11Resource*uav_resource=nullptr;D3D11_RESOURCE_DIMENSION uav_parent_dimension{};D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc{};
''')
m.BODIES[('SeFakeDevice','CreateUnorderedAccessView')]='''++se_fake.uav_calls;se_fake.uav_validate=!ppUAView;se_fake.uav_default=!pDesc;se_fake.uav_resource=pResource;se_fake.uav_desc_source=pDesc;
 if(!pResource){se_fake_reject("UAV null resource");return E_FAIL;}pResource->GetType(&se_fake.uav_parent_dimension);if(se_fake.uav_mutate&&se_fake.uav_guest)se_fake.uav_guest[16]^=0xff;
 D3D11_UNORDERED_ACCESS_VIEW_DESC owned{};if(pDesc)std::memcpy(&owned,pDesc,20);
 else if(se_fake.uav_parent_dimension==D3D11_RESOURCE_DIMENSION_TEXTURE3D){D3D11_TEXTURE3D_DESC rd{};static_cast<ID3D11Texture3D*>(pResource)->GetDesc(&rd);owned.Format=rd.Format;owned.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE3D;owned.Texture3D.MipSlice=0;owned.Texture3D.FirstWSlice=0;owned.Texture3D.WSize=rd.Depth;}
 else{D3D11_TEXTURE2D_DESC rd{};static_cast<ID3D11Texture2D*>(pResource)->GetDesc(&rd);owned.Format=rd.Format;owned.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2D;owned.Texture2D.MipSlice=0;}
 std::memcpy(&se_fake.uav_desc,&owned,20);if(!ppUAView)return FAILED(se_fake.uav_hr)?se_fake.uav_hr:S_FALSE;*ppUAView=nullptr;if(se_fake.uav_success_null)return S_OK;if(FAILED(se_fake.uav_hr)&&!se_fake.uav_fail_object)return se_fake.uav_hr;
 auto*v=new SeFakeUAV();v->refs=1;v->parent=pResource;v->parent->AddRef();std::memcpy(&v->desc,&owned,20);++se_fake.uav_alive;se_fake.last_uav=v;*ppUAView=v;return se_fake.uav_hr;'''
m.BODIES[('SeFakeUAV','QueryInterface')]='''++se_fake.uav_qi;if(!ppvObject)return E_POINTER;*ppvObject=nullptr;const GUID ids[]={__uuidof(IUnknown),__uuidof(ID3D11DeviceChild),__uuidof(ID3D11View),__uuidof(ID3D11UnorderedAccessView)};for(const auto&id:ids)if(!std::memcmp(&riid,&id,16)){*ppvObject=static_cast<ID3D11UnorderedAccessView*>(this);++refs;return S_OK;}return E_NOINTERFACE;'''
m.BODIES[('SeFakeUAV','Release')]='''++se_fake.uav_releases;ULONG n=--refs;if(!n){parent->Release();--se_fake.uav_alive;delete this;}return n;'''
m.BODIES[('SeFakeUAV','GetDevice')]='''++se_fake.uav_device;parent->GetDevice(ppDevice);'''
m.BODIES[('SeFakeUAV','GetResource')]='''++se_fake.uav_resource_calls;if(!ppResource){se_fake_reject("UAV GetResource output");return;}parent->AddRef();*ppResource=parent;'''
m.BODIES[('SeFakeUAV','GetDesc')]='''++se_fake.uav_desc_calls;if(!pDesc){se_fake_reject("UAV GetDesc output");return;}std::memcpy(pDesc,&desc,20);if(se_fake.uav_wrong_return_dimension)pDesc->ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2D;'''
sys.argv=[__file__,a.native_include,str(a.output)];assert m.main()==0;s=a.output.read_text()
for cls,iface in [('SeFakeVertexShader','ID3D11VertexShader'),('SeFakePixelShader','ID3D11PixelShader'),('SeFakeComputeShader','ID3D11ComputeShader')]:s=s.replace('struct '+cls+' final : public '+iface+' {','struct '+cls+' final : public '+iface+' {\n ID3D11Device*parent=nullptr;')
for cls,iface,desc in [('SeFakeTexture3D','ID3D11Texture3D','D3D11_TEXTURE3D_DESC'),('SeFakeTexture2D','ID3D11Texture2D','D3D11_TEXTURE2D_DESC')]:s=s.replace('struct '+cls+' final : public '+iface+' {','struct '+cls+' final : public '+iface+' {\n ID3D11Device*parent=nullptr;'+desc+' desc{};')
for cls,iface,desc in [('SeFakeSRV','ID3D11ShaderResourceView','D3D11_SHADER_RESOURCE_VIEW_DESC'),('SeFakeUAV','ID3D11UnorderedAccessView','D3D11_UNORDERED_ACCESS_VIEW_DESC')]:s=s.replace('struct '+cls+' final : public '+iface+' {','struct '+cls+' final : public '+iface+' {\n ID3D11Resource*parent=nullptr;'+desc+' desc{};')
a.output.write_text(s)
