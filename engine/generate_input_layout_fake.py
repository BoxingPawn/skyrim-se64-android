"""Synthetic recorded native provider; no actual game shader bytes or GPU proof."""
from pathlib import Path
import argparse,subprocess,sys
p=argparse.ArgumentParser();p.add_argument('native_include');p.add_argument('output',type=Path);a=p.parse_args();base=Path(__file__).parent
subprocess.run([sys.executable,str(base/'generate_vertex_fake.py'),a.native_include,str(a.output)],check=True)
s=a.output.read_text();s=s.replace('struct SeFakeTrace {','''struct SeFakeTrace {
 unsigned layout_calls=0,layout_alive=0,layout_releases=0,layout_qi_calls=0,layout_device_calls=0;
 UINT layout_count=0;SIZE_T layout_size=0;const void*layout_signature_source=nullptr;const D3D11_INPUT_ELEMENT_DESC*layout_descriptor_source=nullptr;
 bool layout_validate=false,layout_fail=false,layout_fail_nonnull=false,layout_success_null=false,layout_mutate=false,layout_qi_fail=false,layout_qi_null=false,layout_device_null=false;
 uint8_t*layout_guest_descriptors=nullptr,*layout_guest_name=nullptr,*layout_guest_signature=nullptr;
 std::vector<D3D11_INPUT_ELEMENT_DESC>layout_elements;std::vector<std::string>layout_names;std::vector<uint8_t>layout_bytes;
''')
start=s.index('struct SeFakeComputeShader final');end=s.index('\n};',start)+3
child=s[start:end].replace('SeFakeComputeShader','SeFakeInputLayout').replace('ID3D11ComputeShader','ID3D11InputLayout').replace('shader_releases','layout_releases').replace('shader_alive','layout_alive').replace('shader_device_calls','layout_device_calls').replace('compute GetDevice','layout GetDevice')
child=child.replace('if(!ppvObject)return E_POINTER;*ppvObject=nullptr;','++se_fake.layout_qi_calls;if(!ppvObject)return E_POINTER;*ppvObject=nullptr;if(se_fake.layout_qi_fail)return E_NOINTERFACE;if(se_fake.layout_qi_null)return S_OK;')
child=child.replace('++se_fake.layout_device_calls;if(!ppDevice)','++se_fake.layout_device_calls;if(se_fake.layout_device_null){if(ppDevice)*ppDevice=nullptr;return;}if(!ppDevice)')
s=s[:end]+'\n\n'+child+s[end:]
old='return se_fake_reject_hresult("ID3D11Device::CreateInputLayout");'
body='''++se_fake.layout_calls;se_fake.layout_count=NumElements;se_fake.layout_size=BytecodeLength;se_fake.layout_signature_source=pShaderBytecodeWithInputSignature;se_fake.layout_descriptor_source=pInputElementDescs;se_fake.layout_validate=!ppInputLayout;
 if(se_fake.layout_mutate){if(se_fake.layout_guest_descriptors)se_fake.layout_guest_descriptors[8]^=0xff;if(se_fake.layout_guest_name)se_fake.layout_guest_name[0]^=0xff;if(se_fake.layout_guest_signature)se_fake.layout_guest_signature[0]^=0xff;}
 se_fake.layout_elements.clear();se_fake.layout_names.clear();if(NumElements){se_fake.layout_elements.assign(pInputElementDescs,pInputElementDescs+NumElements);for(UINT i=0;i<NumElements;++i)se_fake.layout_names.emplace_back(pInputElementDescs[i].SemanticName);}
 const auto*bytes=static_cast<const uint8_t*>(pShaderBytecodeWithInputSignature);se_fake.layout_bytes.assign(bytes,bytes+BytecodeLength);
 if(se_fake.layout_fail){if(ppInputLayout)*ppInputLayout=nullptr;return E_INVALIDARG;}
 if(!ppInputLayout)return S_FALSE;if(se_fake.layout_success_null){*ppInputLayout=nullptr;return S_OK;}
 auto*layout=new SeFakeInputLayout();layout->refs=1;layout->parent=static_cast<ID3D11Device*>(se_fake_device_ptr);layout->parent->AddRef();++se_fake.layout_alive;*ppInputLayout=layout;return se_fake.layout_fail_nonnull?E_INVALIDARG:S_OK;'''
assert s.count(old)==1;s=s.replace(old,body);a.output.write_text(s)
