"""Synthetic recording Texture1D Map provider with existing3D SRV/UAV fakes."""
from pathlib import Path
import argparse,runpy,sys
p=Path(__file__).parent;q=argparse.ArgumentParser(description=__doc__);q.add_argument('native_include');q.add_argument('output',type=Path);a=q.parse_args();sys.argv=[str(p/'generate_texture3d_uav_fake.py'),a.native_include,str(a.output)];m=runpy.run_path(str(p/'generate_texture3d_uav_fake.py'))['m']
m.FAKES.insert(0,('SeFakeTexture1D','ID3D11Texture1D',['IUnknown','ID3D11DeviceChild','ID3D11Resource','ID3D11Texture1D']))
m.PREAMBLE=m.PREAMBLE.replace('struct SeFakeTrace {','''struct SeFakeTrace {
 unsigned texture1d_calls=0,texture1d_alive=0,texture1d_releases=0,texture1d_qi=0,texture1d_device=0,texture1d_type=0,texture1d_desc_calls=0;
 bool texture1d_validate=false,texture1d_initial=false,texture1d_success_null=false,texture1d_fail_object=false,texture1d_mutate=false;
 HRESULT texture1d_hr=S_OK;uint8_t*texture1d_guest=nullptr;const void*texture1d_desc_source=nullptr;D3D11_TEXTURE1D_DESC texture1d_desc{};
''')
for method in ['CreateTexture3D']:
 m.BODIES[('SeFakeDevice','CreateTexture1D')]=m.BODIES[('SeFakeDevice',method)].replace('texture3d','texture1d').replace('Texture3D','Texture1D').replace(',36',',32')
for method in ['QueryInterface','Release','GetDevice','GetType','GetDesc']:
 m.BODIES[('SeFakeTexture1D',method)]=m.BODIES[('SeFakeTexture3D',method)].replace('texture3d','texture1d').replace('Texture3D','Texture1D').replace('TEXTURE3D','TEXTURE1D').replace(',36',',32')
old=m.BODIES[('SeFakeDevice','CreateShaderResourceView')]
old=old.replace('else if(se_fake.srv_parent_dimension==D3D11_RESOURCE_DIMENSION_TEXTURE3D)', 'else if(se_fake.srv_parent_dimension==D3D11_RESOURCE_DIMENSION_TEXTURE1D){D3D11_TEXTURE1D_DESC rd{};static_cast<ID3D11Texture1D*>(pResource)->GetDesc(&rd);owned.Format=rd.Format;owned.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE1D;owned.Texture1D.MostDetailedMip=0;owned.Texture1D.MipLevels=rd.MipLevels;}\n else if(se_fake.srv_parent_dimension==D3D11_RESOURCE_DIMENSION_TEXTURE3D)')
m.BODIES[('SeFakeDevice','CreateShaderResourceView')]=old
m.BODIES[('SeFakeSRV','GetDesc')]=m.BODIES[('SeFakeSRV','GetDesc')].replace('desc.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE3D','(desc.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE3D||desc.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE1D)')
m.PREAMBLE=m.PREAMBLE.replace('struct SeFakeTrace {','''struct SeFakeTrace {
 unsigned map_calls=0,unmap_calls=0,copy_calls=0;HRESULT map_hr=S_OK;bool map_null=false,map_short=false;
 ID3D11Resource*map_resource=nullptr;uint8_t*map_data=nullptr;UINT map_row=0,map_depth=0,map_type=0,map_flags=0,map_sub=0;
''')
m.BODIES[('SeFakeContext','Map')]='''++se_fake.map_calls;se_fake.map_resource=pResource;se_fake.map_sub=Subresource;se_fake.map_type=MapType;se_fake.map_flags=MapFlags;
 if(FAILED(se_fake.map_hr))return se_fake.map_hr;
 auto*t=dynamic_cast<SeFakeTexture1D*>(pResource);if(!t||Subresource||MapFlags||!pMappedResource||t->mapped){se_fake_reject("recordedMap profile");return E_INVALIDARG;}
 if(MapType==D3D11_MAP_WRITE_DISCARD)t->storage.assign((size_t)t->desc.Width*4,0xcd);
 else if(MapType!=D3D11_MAP_READ){se_fake_reject("recordedMap type");return E_INVALIDARG;}
 t->mapped=true;pMappedResource->pData=se_fake.map_null?nullptr:t->storage.data();pMappedResource->RowPitch=se_fake.map_short?1:(UINT)t->storage.size()+16;pMappedResource->DepthPitch=(UINT)t->storage.size()+48;
 se_fake.map_data=static_cast<uint8_t*>(pMappedResource->pData);se_fake.map_row=pMappedResource->RowPitch;se_fake.map_depth=pMappedResource->DepthPitch;return se_fake.map_hr;'''
m.BODIES[('SeFakeContext','Unmap')]='''++se_fake.unmap_calls;auto*t=dynamic_cast<SeFakeTexture1D*>(pResource);if(!t||Subresource||!t->mapped){se_fake_reject("recordedUnmap profile");return;}t->mapped=false;'''
m.BODIES[('SeFakeContext','CopyResource')]='''++se_fake.copy_calls;auto*dst=dynamic_cast<SeFakeTexture1D*>(pDstResource);auto*src=dynamic_cast<SeFakeTexture1D*>(pSrcResource);if(!dst||!src||dst->mapped||src->mapped){se_fake_reject("recordedCopyResource profile");return;}dst->storage=src->storage;'''
sys.argv=[__file__,a.native_include,str(a.output)];assert m.main()==0;s=a.output.read_text()
for cls,iface in [('SeFakeVertexShader','ID3D11VertexShader'),('SeFakePixelShader','ID3D11PixelShader'),('SeFakeComputeShader','ID3D11ComputeShader')]:s=s.replace('struct '+cls+' final : public '+iface+' {','struct '+cls+' final : public '+iface+' {\n ID3D11Device*parent=nullptr;')
for cls,iface,desc in [('SeFakeTexture1D','ID3D11Texture1D','D3D11_TEXTURE1D_DESC'),('SeFakeTexture3D','ID3D11Texture3D','D3D11_TEXTURE3D_DESC'),('SeFakeTexture2D','ID3D11Texture2D','D3D11_TEXTURE2D_DESC')]:s=s.replace('struct '+cls+' final : public '+iface+' {','struct '+cls+' final : public '+iface+' {\n ID3D11Device*parent=nullptr;'+desc+' desc{};')
for cls,iface,desc in [('SeFakeSRV','ID3D11ShaderResourceView','D3D11_SHADER_RESOURCE_VIEW_DESC'),('SeFakeUAV','ID3D11UnorderedAccessView','D3D11_UNORDERED_ACCESS_VIEW_DESC')]:s=s.replace('struct '+cls+' final : public '+iface+' {','struct '+cls+' final : public '+iface+' {\n ID3D11Resource*parent=nullptr;'+desc+' desc{};')
s=s.replace('struct SeFakeTexture1D final : public ID3D11Texture1D {','struct SeFakeTexture1D final : public ID3D11Texture1D {\n std::vector<uint8_t>storage;bool mapped=false;')
a.output.write_text(s)
