"""Private fake native header generation; no actual shader payload or GPU claim."""
from pathlib import Path
import importlib.util,sys,argparse
p=Path(__file__).parent
parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('native_include');parser.add_argument('output',type=Path);parser.add_argument('--generator',type=Path,default=p/'d3d11/guest_fake_generator.py');args=parser.parse_args()
spec=importlib.util.spec_from_file_location('base_fake',args.generator);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
m.FAKES.insert(0,('SeFakeComputeShader','ID3D11ComputeShader',['IUnknown','ID3D11DeviceChild','ID3D11ComputeShader']))
m.FAKES.insert(0,('SeFakePixelShader','ID3D11PixelShader',['IUnknown','ID3D11DeviceChild','ID3D11PixelShader']))
m.FAKES.insert(0,('SeFakeVertexShader','ID3D11VertexShader',['IUnknown','ID3D11DeviceChild','ID3D11VertexShader']))
m.PREAMBLE=m.PREAMBLE.replace('struct SeFakeTrace {','''struct SeFakeTrace {
  unsigned shader_calls=0,shader_alive=0,shader_releases=0,shader_device_calls=0;
  unsigned shader_private_data_sets=0;std::vector<uint8_t>shader_private_data;
  unsigned vertex_calls=0,pixel_calls=0,compute_calls=0,shader_stage=0;
  size_t shader_size=0;const void*shader_source=nullptr;bool shader_validate=false;
  bool shader_fail=false,shader_success_null=false,shader_mutate=false;
  uint8_t*shader_guest=nullptr;std::vector<uint8_t>shader_bytes;
''')
m.BODIES[('SeFakeDevice','CreateVertexShader')]='''++se_fake.vertex_calls;se_fake.shader_stage=1;++se_fake.shader_calls;se_fake.shader_source=pShaderBytecode;se_fake.shader_size=BytecodeLength;se_fake.shader_validate=!ppVertexShader;
 if(pClassLinkage){se_fake_reject("vertex unexpected linkage");return E_FAIL;}
 if(se_fake.shader_mutate&&se_fake.shader_guest)se_fake.shader_guest[0]^=0xff;
 const uint8_t*bytes=static_cast<const uint8_t*>(pShaderBytecode);se_fake.shader_bytes.assign(bytes,bytes+BytecodeLength);
 if(se_fake.shader_fail){if(ppVertexShader)*ppVertexShader=nullptr;return E_INVALIDARG;}
 if(!ppVertexShader)return S_FALSE;if(se_fake.shader_success_null){*ppVertexShader=nullptr;return S_OK;}
 auto*shader=new SeFakeVertexShader();shader->refs=1;shader->parent=static_cast<ID3D11Device*>(se_fake_device_ptr);shader->parent->AddRef();++se_fake.shader_alive;*ppVertexShader=shader;return S_OK;'''
m.BODIES[('SeFakeVertexShader','QueryInterface')]='''if(!ppvObject)return E_POINTER;*ppvObject=nullptr;
 const GUID unknown=__uuidof(IUnknown),child=__uuidof(ID3D11DeviceChild),vertex=__uuidof(ID3D11VertexShader);
 if(!std::memcmp(&riid,&unknown,16)||!std::memcmp(&riid,&child,16)||!std::memcmp(&riid,&vertex,16)){*ppvObject=static_cast<ID3D11VertexShader*>(this);++refs;return S_OK;}return E_NOINTERFACE;'''
m.BODIES[('SeFakeVertexShader','Release')]='''++se_fake.shader_releases;ULONG n=--refs;if(!n){parent->Release();--se_fake.shader_alive;delete this;}return n;'''
m.BODIES[('SeFakeVertexShader','GetDevice')]='''++se_fake.shader_device_calls;if(!ppDevice){se_fake_reject("vertex GetDevice output");return;}parent->AddRef();*ppDevice=parent;'''
m.BODIES[('SeFakeDevice','CreatePixelShader')]=m.BODIES[('SeFakeDevice','CreateVertexShader')].replace('vertex_calls','pixel_calls').replace('shader_stage=1','shader_stage=2').replace('ppVertexShader','ppPixelShader').replace('SeFakeVertexShader','SeFakePixelShader').replace('vertex unexpected','pixel unexpected')
for method in ['QueryInterface','Release','GetDevice']:
 m.BODIES[('SeFakePixelShader',method)]=m.BODIES[('SeFakeVertexShader',method)].replace('ID3D11VertexShader','ID3D11PixelShader').replace('vertex GetDevice','pixel GetDevice')
m.BODIES[('SeFakeDevice','CreateComputeShader')]=m.BODIES[('SeFakeDevice','CreateVertexShader')].replace('vertex_calls','compute_calls').replace('shader_stage=1','shader_stage=3').replace('ppVertexShader','ppComputeShader').replace('SeFakeVertexShader','SeFakeComputeShader').replace('vertex unexpected','compute unexpected')
for method in ['QueryInterface','Release','GetDevice']:
 m.BODIES[('SeFakeComputeShader',method)]=m.BODIES[('SeFakeVertexShader',method)].replace('ID3D11VertexShader','ID3D11ComputeShader').replace('vertex GetDevice','compute GetDevice')
for fake in ['SeFakeVertexShader','SeFakePixelShader','SeFakeComputeShader']:
 m.BODIES[(fake,'SetPrivateData')]='''if(!pData||!DataSize){se_fake_reject("shader SetPrivateData args");return E_INVALIDARG;}
 ++se_fake.shader_private_data_sets;const uint8_t*bytes=static_cast<const uint8_t*>(pData);se_fake.shader_private_data.assign(bytes,bytes+DataSize);return S_OK;'''
sys.argv=[__file__,args.native_include,str(args.output)];assert m.main()==0
f=args.output;s=f.read_text();s=s.replace('struct SeFakeVertexShader final : public ID3D11VertexShader {','struct SeFakeVertexShader final : public ID3D11VertexShader {\n ID3D11Device*parent=nullptr;');s=s.replace('struct SeFakePixelShader final : public ID3D11PixelShader {','struct SeFakePixelShader final : public ID3D11PixelShader {\n ID3D11Device*parent=nullptr;');s=s.replace('struct SeFakeComputeShader final : public ID3D11ComputeShader {','struct SeFakeComputeShader final : public ID3D11ComputeShader {\n ID3D11Device*parent=nullptr;');f.write_text(s)
