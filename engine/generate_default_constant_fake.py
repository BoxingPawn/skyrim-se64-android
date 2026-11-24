"""Extend only the recorded synthetic provider with per-buffer descriptors."""
from pathlib import Path
import argparse,subprocess,sys
p=argparse.ArgumentParser();p.add_argument('native_include');p.add_argument('output',type=Path);a=p.parse_args();base=Path(__file__).parent
subprocess.run([sys.executable,str(base/'generate_vertex_fake.py'),a.native_include,str(a.output)],check=True)
s=a.output.read_text().replace('struct SeFakeBuffer final : public ID3D11Buffer {','struct SeFakeBuffer final : public ID3D11Buffer {\n D3D11_BUFFER_DESC descriptor{};')
s=s.replace('SeFakeBuffer*b=new SeFakeBuffer();b->width=pDesc->ByteWidth;','SeFakeBuffer*b=new SeFakeBuffer();b->descriptor=*pDesc;b->width=pDesc->ByteWidth;')
s=s.replace('se_fake_reject("ID3D11Buffer::GetDesc");','if(pDesc)*pDesc=descriptor;else se_fake_reject("ID3D11Buffer::GetDesc null");')
s=s.replace('struct SeFakeTrace {','struct SeFakeTrace {\n bool buffer_mutate=false,buffer_success_null=false;uint8_t*buffer_guest=nullptr;')
s=s.replace('if(pInitialData){c.pitch=', 'if(se_fake.buffer_mutate&&se_fake.buffer_guest)se_fake.buffer_guest[0]^=0xff;\n    if(pInitialData){c.pitch=')
s=s.replace('SeFakeBuffer*b=new SeFakeBuffer();','if(se_fake.buffer_success_null){*ppBuffer=nullptr;return S_OK;}\n    SeFakeBuffer*b=new SeFakeBuffer();')
# The bridge probes native IUnknown identity (Get* returns AddRef'd pointers to
# the same COM object) before adopting a DEFAULT buffer; a real ID3D11Buffer
# answers that QI, so the fake must too instead of recording a violation.
s=s.replace('HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {if(ppvObject)*ppvObject=nullptr;return se_fake_reject_hresult("ID3D11Buffer::QueryInterface");}','''HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {if(!ppvObject)return E_POINTER;*ppvObject=nullptr;
 const GUID unknown=__uuidof(IUnknown),child=__uuidof(ID3D11DeviceChild),resource=__uuidof(ID3D11Resource),buffer=__uuidof(ID3D11Buffer);
 if(!std::memcmp(&riid,&unknown,16)||!std::memcmp(&riid,&child,16)||!std::memcmp(&riid,&resource,16)||!std::memcmp(&riid,&buffer,16)){*ppvObject=static_cast<ID3D11Buffer*>(this);++refs;return S_OK;}return E_NOINTERFACE;}''')
a.output.write_text(s)
