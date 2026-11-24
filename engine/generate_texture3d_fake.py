"""Synthetic Texture3D recording provider extending existing shader fakes."""
from pathlib import Path
import argparse,runpy,sys
p=Path(__file__).parent
parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('native_include');parser.add_argument('output',type=Path);a=parser.parse_args()
sys.argv=[str(p/'generate_vertex_fake.py'),a.native_include,str(a.output)];m=runpy.run_path(str(p/'generate_vertex_fake.py'))['m']
# Independently flatten native interface inheritance; reject shifted SDK slots.
interfaces=m.read_interfaces(str(Path(a.native_include)/'windows/unknwn.h'),str(Path(a.native_include)/'directx/d3d11.h'))
def names(chain):return [name for iface in chain for _,name,_ in m.methods(interfaces[iface])]
assert names(['IUnknown','ID3D11Device'])[6]=='CreateTexture3D'
resource_slots=names(['IUnknown','ID3D11DeviceChild','ID3D11Resource','ID3D11Texture3D'])
assert len(resource_slots)==11 and resource_slots[3]=='GetDevice' and resource_slots[7]=='GetType' and resource_slots[10]=='GetDesc'
m.FAKES.insert(0,('SeFakeTexture3D','ID3D11Texture3D',['IUnknown','ID3D11DeviceChild','ID3D11Resource','ID3D11Texture3D']))
m.PREAMBLE=m.PREAMBLE.replace('struct SeFakeTrace {','''struct SeFakeTrace {
 unsigned texture3d_calls=0,texture3d_alive=0,texture3d_releases=0,texture3d_qi=0,texture3d_device=0,texture3d_type=0,texture3d_desc_calls=0;
 bool texture3d_validate=false,texture3d_initial=false,texture3d_success_null=false,texture3d_fail_object=false,texture3d_mutate=false;
 HRESULT texture3d_hr=S_OK;uint8_t*texture3d_guest=nullptr;const void*texture3d_desc_source=nullptr;D3D11_TEXTURE3D_DESC texture3d_desc{};
''')
m.BODIES[('SeFakeDevice','CreateTexture3D')]='''++se_fake.texture3d_calls;se_fake.texture3d_validate=!ppTexture3D;se_fake.texture3d_initial=!!pInitialData;se_fake.texture3d_desc_source=pDesc;
 if(pInitialData){se_fake_reject("Texture3D unexpected initial data");return E_FAIL;}
 if(se_fake.texture3d_mutate&&se_fake.texture3d_guest)se_fake.texture3d_guest[0]^=0xff;
 std::memcpy(&se_fake.texture3d_desc,pDesc,36);
 if(!ppTexture3D)return FAILED(se_fake.texture3d_hr)?se_fake.texture3d_hr:S_FALSE;
 *ppTexture3D=nullptr;if(se_fake.texture3d_success_null)return S_OK;
 if(FAILED(se_fake.texture3d_hr)&&!se_fake.texture3d_fail_object)return se_fake.texture3d_hr;
 auto*t=new SeFakeTexture3D();t->refs=1;t->parent=static_cast<ID3D11Device*>(se_fake_device_ptr);t->parent->AddRef();std::memcpy(&t->desc,pDesc,36);++se_fake.texture3d_alive;*ppTexture3D=t;return se_fake.texture3d_hr;'''
m.BODIES[('SeFakeTexture3D','QueryInterface')]='''++se_fake.texture3d_qi;if(!ppvObject)return E_POINTER;*ppvObject=nullptr;
 const GUID ids[]={__uuidof(IUnknown),__uuidof(ID3D11DeviceChild),__uuidof(ID3D11Resource),__uuidof(ID3D11Texture3D)};
 for(const auto&id:ids)if(!std::memcmp(&riid,&id,16)){*ppvObject=static_cast<ID3D11Texture3D*>(this);++refs;return S_OK;}return E_NOINTERFACE;'''
m.BODIES[('SeFakeTexture3D','Release')]='''++se_fake.texture3d_releases;ULONG n=--refs;if(!n){parent->Release();--se_fake.texture3d_alive;delete this;}return n;'''
m.BODIES[('SeFakeTexture3D','GetDevice')]='''++se_fake.texture3d_device;if(!ppDevice){se_fake_reject("Texture3D GetDevice output");return;}parent->AddRef();*ppDevice=parent;'''
m.BODIES[('SeFakeTexture3D','GetType')]='''++se_fake.texture3d_type;if(!pResourceDimension){se_fake_reject("Texture3D GetType output");return;}*pResourceDimension=D3D11_RESOURCE_DIMENSION_TEXTURE3D;'''
m.BODIES[('SeFakeTexture3D','GetDesc')]='''++se_fake.texture3d_desc_calls;if(!pDesc){se_fake_reject("Texture3D GetDesc output");return;}std::memcpy(pDesc,&desc,36);'''
sys.argv=[__file__,a.native_include,str(a.output)];assert m.main()==0
s=a.output.read_text()
for cls,iface in [('SeFakeVertexShader','ID3D11VertexShader'),('SeFakePixelShader','ID3D11PixelShader'),('SeFakeComputeShader','ID3D11ComputeShader')]:s=s.replace('struct '+cls+' final : public '+iface+' {','struct '+cls+' final : public '+iface+' {\n ID3D11Device*parent=nullptr;')
s=s.replace('struct SeFakeTexture3D final : public ID3D11Texture3D {','struct SeFakeTexture3D final : public ID3D11Texture3D {\n ID3D11Device*parent=nullptr;D3D11_TEXTURE3D_DESC desc{};');a.output.write_text(s)
