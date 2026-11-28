 /* R21 se64-d3ddirect (dd) + se64-ddcls3 (dd3) + Wave 9 frame-split: BRIDGE LANE of the direct D3D11 call path
  * (d3d11/dd64.h; driver side dd_driver64.h). Included INSIDE class SeD3D11GuestBridge (public section, after bfl64.hpp).
  *
  * Wave 9: Outlines cold/large-stack arms (Map, multi-element setters/IA18, slow ge1p/draw_diag, rare slots
  * 33/35/36/44/45/50/53) so dd_serve's hot frame shrinks from 944B + d8 + 12 GPRs to a compact L1-hot dispatcher,
  * uses same-window hint in IA18 (count==1), and caches Object& references to eliminate redundant mul-by-40. */
 static inline __attribute__((always_inline)) bool dd_slot64(unsigned s){return s<64?((se64_dd_mask_lo64>>s)&1u):s<128?((se64_dd_mask_hi64>>(s-64))&1u):false;}
 static inline __attribute__((always_inline)) uint64_t dd_ret_ld64(const uint8_t*ret){
  if(__builtin_expect(((uintptr_t)ret&7u)==0u,1))return __atomic_load_n(reinterpret_cast<const uint64_t*>(ret),__ATOMIC_RELAXED);
  uint64_t v=0;__builtin_memcpy(&v,ret,8);return v;
 }
 static inline __attribute__((always_inline)) void dd_st64(uint8_t*p,uint64_t v){
  if(__builtin_expect(((uintptr_t)p&7u)==0u,1))__atomic_store_n(reinterpret_cast<uint64_t*>(p),v,__ATOMIC_RELAXED);
  else __builtin_memcpy(p,&v,8);
 }
 static inline __attribute__((always_inline)) void dd_st32(uint8_t*p,uint32_t v){
  if(__builtin_expect(((uintptr_t)p&3u)==0u,1))__atomic_store_n(reinterpret_cast<uint32_t*>(p),v,__ATOMIC_RELAXED);
  else __builtin_memcpy(p,&v,4);
 }
 /* finish_fast(c,0,ret) with c->error==0 (a dd precondition, never set by the lane) */
 inline __attribute__((always_inline)) int dd_finish(SeCpu*c,const uint8_t*ret){c->r[0]=0;c->rip=dd_ret_ld64(ret);c->r[4]+=8;return 0;}
 inline __attribute__((always_inline)) int dd_finish_opt(SeCpu*c,const uint8_t*ret){c->r[0]=0;if(ret){c->rip=dd_ret_ld64(ret);c->r[4]+=8;}return 0;}
 template<bool DirectCall> inline __attribute__((always_inline)) int dd_finish_t(SeCpu*c,const uint8_t*ret){
  if constexpr(DirectCall){c->r[0]=0;return 0;}
  return dd_finish(c,ret);
 }
 static inline __attribute__((always_inline)) uint64_t dd_ld64(const uint8_t*p){uint64_t v;__builtin_memcpy(&v,p,8);return v;}
 void dd_set_dxvk_fused_hooks64(DdDxvkIbVb0DrawFn fdraw,DdDxvkUploadCbFn fcb){dd_dxvk_fused_draw=fdraw;dd_dxvk_upload_cb=fcb;}
 void dd_set_dxvk_exec_batch_hook64(DdDxvkExecBatchFn fbatch){dd_dxvk_exec_batch=fbatch;}

 __attribute__((noinline, cold)) uint8_t dd_map_ready_resolve64(){
  /* Wave 11 bitmask: bit7=resolved, bit0=id+mapping (Unmap ok), bit1=chunks_armed (Map ok), bit2=direct context->Map */
  uint8_t m=0x80u;
  if(identity_windows()&&mapping.check&&mapping.publish&&mapping.revoke){
   m|=1u;
   if(chunks_armed())m|=2u;
   if(guest_map_threshold_resolve64()==UINT32_MAX)m|=4u;
  }
  dd_map_ready=m;
  return m;
 }

 __attribute__((noinline, cold)) int dd_serve_map14_post_slow(
  SeCpu*c,ID3D11DeviceContext*context,SeDdWin64*w,const uint8_t*ret,int resource,uint64_t bytes,
  uint64_t output,uint8_t*po,HRESULT hr,D3D11_MAPPED_SUBRESOURCE result,int stale){
  Object&obj=objects[resource];
  auto*native=static_cast<ID3D11Buffer*>(obj.native);
  if(FAILED(hr)||!result.pData){
   if(free_window()>=0&&FAILED(hr)){
    c->r[0]=(uint32_t)hr;if(ret){c->rip=dd_ret_ld64(ret);c->r[4]+=8;}return SE64_DD_OK_MAP;
   }
   w->carry[0]=UINT64_C(0x74666d6170326432);w->carry[1]=(uint64_t)(uint32_t)hr;w->carry[2]=0;
   w->carry[3]=0;w->carry[4]=(uint64_t)(uintptr_t)context;w->carry[5]=(uint64_t)(uintptr_t)native;
   w->carry[6]=bytes;w->carry[7]=(uint64_t)(unsigned)resource;w->carry[8]=output;w->carry[9]=FAILED(hr)?1u:2u;
   w->miss_n=0;return SE64_DD_PARK;
  }
  const uint64_t got=(uint64_t)(uintptr_t)result.pData;
  const uint64_t fb=~maps_used_mask;
  const int free_k=fb?__builtin_ctzll(fb):-1;
  if(se_d3d11_chunk_registered64(&map_chunks,got,bytes)&&se64_dd_span_rw_hint64(w,got,bytes,&dd_chunk_win_hint)!=nullptr){
   if(stale>=0&&maps[stale].chunked&&maps[stale].resource==(void*)native){
    const unsigned s=(unsigned)stale;
    maps[s].data=static_cast<uint8_t*>(result.pData);maps[s].bytes=bytes;maps[s].stale=false;maps[s].unmapped_at=0;
    maps[s].no_overwrite=(obj.tf_flags&2)!=0;
    if(obj.stale_hint==s+1)obj.stale_hint=0;
    obj.window_hint=(unsigned char)(s+1);
    se_d3d11_chunk_served64(&map_chunks);
    dd_st64(po,got);dd_st32(po+8,result.RowPitch);dd_st32(po+12,result.DepthPitch);
    c->r[0]=(uint32_t)hr;if(ret){c->rip=dd_ret_ld64(ret);c->r[4]+=8;}return SE64_DD_OK_MAP;
   }
   if(free_k>=0){
    const int s=free_k;
    if(!maps[s].resource){context->AddRef();native->AddRef();}
    {Mapped nm={context,native,static_cast<uint8_t*>(result.pData),bytes,(unsigned)resource};nm.chunked=true;nm.no_overwrite=(obj.tf_flags&2)!=0;map_slot_set((unsigned)s,nm);}
    obj.window_hint=(unsigned char)(s+1);
    se_d3d11_chunk_served64(&map_chunks);
    dd_st64(po,got);dd_st32(po+8,result.RowPitch);dd_st32(po+12,result.DepthPitch);
    c->r[0]=(uint32_t)hr;if(ret){c->rip=dd_ret_ld64(ret);c->r[4]+=8;}return SE64_DD_OK_MAP;
   }
  }
  int takeover=-1;
  for(unsigned s=0;s<SE_D3D11_GUEST_MAP_WINDOWS;++s){
   const Mapped&m=maps[s];
   if(!m.resource||!m.stale)continue;
   if(m.resource_slot!=(unsigned)resource&&m.bytes==bytes&&got==(uint64_t)(uintptr_t)m.data){takeover=(int)s;break;}
  }
  if(takeover>=0&&se64_dd_span_rw64(w,got,bytes)!=nullptr){
   const unsigned s=(unsigned)takeover;
   const bool was_chunked=maps[s].chunked;
   release_mapping_refs(s);
   context->AddRef();native->AddRef();
   {Mapped nm={context,native,static_cast<uint8_t*>(result.pData),bytes,(unsigned)resource};nm.chunked=was_chunked;nm.no_overwrite=(obj.tf_flags&2)!=0;map_slot_set((unsigned)s,nm);}
   obj.window_hint=(unsigned char)(s+1);
   dd_st64(po,got);dd_st32(po+8,result.RowPitch);dd_st32(po+12,result.DepthPitch);
   c->r[0]=(uint32_t)hr;if(ret){c->rip=dd_ret_ld64(ret);c->r[4]+=8;}return SE64_DD_OK_MAP;
  }
  w->carry[0]=UINT64_C(0x74666d6170326432);w->carry[1]=(uint64_t)(uint32_t)hr;w->carry[2]=got;
  w->carry[3]=(uint64_t)result.RowPitch|((uint64_t)result.DepthPitch<<32);w->carry[4]=(uint64_t)(uintptr_t)context;w->carry[5]=(uint64_t)(uintptr_t)native;
  w->carry[6]=bytes;w->carry[7]=(uint64_t)(unsigned)resource;w->carry[8]=output;w->carry[9]=0;
  w->miss_addr=got;w->miss_n=(uint32_t)bytes;w->miss_rw=1u;
  return SE64_DD_PARK;
 }

 __attribute__((noinline, cold)) int dd_serve_map14_slow(
  SeCpu*c,ID3D11DeviceContext*context,SeDdWin64*w,const uint8_t*ret,uint8_t mr,uint32_t type,
  int resource,uint64_t bytes,uint64_t output,uint8_t*po){
  Object&obj=objects[resource];
  auto*native=static_cast<ID3D11Buffer*>(obj.native);
  /* Wave 48: O(1) fast path when obj.map_count==0 (no existing window for this resource: skip 64-slot scan!). */
  if(__builtin_expect(obj.map_count==0u,1)){
   if(__builtin_expect(~maps_used_mask==0u,0))return SE64_DD_DECLINE;
   D3D11_MAPPED_SUBRESOURCE result{};
   const HRESULT hr=__builtin_expect((mr&4u)!=0u,1)
    ?context->Map(native,0,(D3D11_MAP)type,0,&result)
    :guest_map(c,context,native,0,type,0,"buffer",D3D11_USAGE_DYNAMIC,D3D11_CPU_ACCESS_WRITE,0,(UINT)bytes,1,DXGI_FORMAT_UNKNOWN,&result);
   return dd_serve_map14_post_slow(c,context,w,ret,resource,bytes,output,po,hr,result,-1);
  }
  int stale=-1,free_k=-1;uint8_t cand[SE_D3D11_GUEST_MAP_WINDOWS];unsigned ncand=0;
  for(unsigned s=0;s<SE_D3D11_GUEST_MAP_WINDOWS;++s){
   const Mapped&m=maps[s];
   if(!m.resource){if(free_k<0)free_k=(int)s;continue;}
   const bool own=m.resource_slot==(unsigned)resource;
   if(own&&!m.subresource){if(!m.stale)return SE64_DD_DECLINE;if(stale<0)stale=(int)s;}
   if(own&&m.stale)cand[ncand++]=(uint8_t)s;
  }
  if(stale>=0){
   if(maps[stale].resource!=(void*)native||maps[stale].bytes!=bytes)return SE64_DD_DECLINE;
   if(!se64_dd_span_rw_hint64(w,(uint64_t)(uintptr_t)maps[stale].data,bytes,&dd_chunk_win_hint))return SE64_DD_MISS;
  }else if(free_k<0)return SE64_DD_DECLINE;
  D3D11_MAPPED_SUBRESOURCE result{};
  const HRESULT hr=__builtin_expect((mr&4u)!=0u,1)
   ?context->Map(native,0,(D3D11_MAP)type,0,&result)
   :guest_map(c,context,native,0,type,0,"buffer",D3D11_USAGE_DYNAMIC,D3D11_CPU_ACCESS_WRITE,0,(UINT)bytes,1,DXGI_FORMAT_UNKNOWN,&result);
  if(__builtin_expect(FAILED(hr)||!result.pData,0))
   return dd_serve_map14_post_slow(c,context,w,ret,resource,bytes,output,po,hr,result,-1);
  const uint64_t got=(uint64_t)(uintptr_t)result.pData;
  int revive=-1,own_chunk=-1;
  for(unsigned i=0;i<ncand;++i){
   const unsigned s=cand[i];const Mapped&m=maps[s];
   if(!m.resource||!m.stale)continue;
   const bool own=m.resource_slot==(unsigned)resource;
   if(revive<0&&own&&!m.subresource&&m.resource==(void*)native&&m.bytes==bytes&&got==(uint64_t)(uintptr_t)m.data)revive=(int)s;
   if(own_chunk<0&&m.chunked&&own&&m.resource==(void*)native)own_chunk=(int)s;
  }
  if(revive>=0&&(revive==stale||se64_dd_span_rw_hint64(w,got,bytes,&dd_chunk_win_hint)!=nullptr)){
   const unsigned s=(unsigned)revive;
   map_slot_revive(s);
   obj.window_hint=(unsigned char)(s+1);
   dd_st64(po,got);dd_st32(po+8,result.RowPitch);dd_st32(po+12,result.DepthPitch);
   c->r[0]=(uint32_t)hr;if(ret){c->rip=dd_ret_ld64(ret);c->r[4]+=8;}return SE64_DD_OK_MAP;
  }
  return dd_serve_map14_post_slow(c,context,w,ret,resource,bytes,output,po,hr,result,own_chunk);
 }

 template<bool DirectCall=false>
 __attribute__((noinline)) int dd_serve_map14(SeCpu*c,ID3D11DeviceContext*context,SeDdWin64*w,const uint8_t*ret){
  uint8_t mr=dd_map_ready;
  if(__builtin_expect(!(mr&0x80u),0))mr=dd_map_ready_resolve64();
  if(__builtin_expect((mr&3u)!=3u,0))return SE64_DD_DECLINE;
  const uint32_t sub=(uint32_t)c->r[8],type=(uint32_t)c->r[9];
  if(sub||(type!=D3D11_MAP_WRITE_DISCARD&&type!=D3D11_MAP_WRITE_NO_OVERWRITE))return SE64_DD_DECLINE;
  const uint8_t*sa=se64_dd_span64(w,c->r[4]+(DirectCall?32u:40u),16);if(!sa)return SE64_DD_MISS; /* winarg 4 (flags), 5 (output) */
  const uint32_t flags=(uint32_t)dd_ld64(sa);const uint64_t output=dd_ld64(sa+8);
  if(flags||!output)return SE64_DD_DECLINE;
  const int resource=bfl_object(c->r[2]);
  if(resource<0)return SE64_DD_DECLINE;
  Object&obj=objects[resource];
  if(obj.role!=18)return SE64_DD_DECLINE;
  if(!(obj.tf_flags&1))return SE64_DD_DECLINE;
  if(type==D3D11_MAP_WRITE_NO_OVERWRITE&&!(obj.tf_flags&2))return SE64_DD_DECLINE;
  const uint64_t bytes=obj.bytes;
  if(!bytes||bytes>SE_D3D11_GUEST_MAP_MAX_BYTES)return SE64_DD_DECLINE;
  uint8_t*const po=se64_dd_span_rw64(w,output,16);if(!po)return SE64_DD_MISS;
  dd_cache.invalidate_cb((unsigned)resource);
  /* Wave 13+20 fast path: 99.99% of steady-state dynamic CB Maps have mc==1 with a valid stale hint.
   * DirectCall=true eliminates ret spill across context->Map, dd_ret_ld64, and c->rip/c->r[4] updates. */
  if(__builtin_expect(obj.map_count==1u,1)){
   const unsigned char sh=obj.stale_hint,wh=obj.window_hint;
   int stale=-1;
   if(sh&&sh<=SE_D3D11_GUEST_MAP_WINDOWS&&maps[sh-1].resource&&maps[sh-1].resource_slot==(unsigned)resource)stale=(int)(sh-1);
   else if(wh&&wh<=SE_D3D11_GUEST_MAP_WINDOWS&&maps[wh-1].resource&&maps[wh-1].resource_slot==(unsigned)resource)stale=(int)(wh-1);
   if(__builtin_expect(stale>=0,1)){
    Mapped&m=maps[stale];
    if(__builtin_expect(!m.subresource,1)){
     if(__builtin_expect(!m.stale,0))return SE64_DD_DECLINE;
     auto*native=static_cast<ID3D11Buffer*>(obj.native);
     if(__builtin_expect(m.resource!=(void*)native||m.bytes!=bytes,0))return SE64_DD_DECLINE;
     /* Wave 47: chunked dynamic Maps return a new sub-slice pointer 99%+ of the time; defer span check until post-Map! */
     if(__builtin_expect(!m.chunked&&!se64_dd_span_rw_hint64(w,(uint64_t)(uintptr_t)m.data,bytes,&dd_chunk_win_hint),0))return SE64_DD_MISS;
     D3D11_MAPPED_SUBRESOURCE result{};
     const HRESULT hr=__builtin_expect((mr&4u)!=0u,1)
      ?context->Map(native,0,(D3D11_MAP)type,0,&result)
      :guest_map(c,context,native,0,type,0,"buffer",D3D11_USAGE_DYNAMIC,D3D11_CPU_ACCESS_WRITE,0,(UINT)bytes,1,DXGI_FORMAT_UNKNOWN,&result);
     if(__builtin_expect(FAILED(hr)||!result.pData,0))
      return dd_serve_map14_post_slow(c,context,w,DirectCall?nullptr:ret,resource,bytes,output,po,hr,result,stale);
     const uint64_t got=(uint64_t)(uintptr_t)result.pData;
     if(got==(uint64_t)(uintptr_t)m.data){
      if(__builtin_expect(m.chunked&&!se64_dd_span_rw_hint64(w,got,bytes,&dd_chunk_win_hint),0))
       return dd_serve_map14_post_slow(c,context,w,DirectCall?nullptr:ret,resource,bytes,output,po,hr,result,stale);
      map_slot_revive((unsigned)stale);
      obj.window_hint=(unsigned char)(stale+1);
      dd_st64(po,got);dd_st32(po+8,result.RowPitch);dd_st32(po+12,result.DepthPitch);
      c->r[0]=(uint32_t)hr;if constexpr(!DirectCall){c->rip=dd_ret_ld64(ret);c->r[4]+=8;}return SE64_DD_OK_MAP;
     }
     if(__builtin_expect(m.chunked&&se_d3d11_chunk_registered64(&map_chunks,got,bytes)&&se64_dd_span_rw_hint64(w,got,bytes,&dd_chunk_win_hint)!=nullptr,1)){
      m.data=static_cast<uint8_t*>(result.pData);m.bytes=bytes;m.stale=false;m.unmapped_at=0;
      m.no_overwrite=(obj.tf_flags&2)!=0;
      if(obj.stale_hint==stale+1)obj.stale_hint=0;
      obj.window_hint=(unsigned char)(stale+1);
      se_d3d11_chunk_served64(&map_chunks);
      dd_st64(po,got);dd_st32(po+8,result.RowPitch);dd_st32(po+12,result.DepthPitch);
      c->r[0]=(uint32_t)hr;if constexpr(!DirectCall){c->rip=dd_ret_ld64(ret);c->r[4]+=8;}return SE64_DD_OK_MAP;
     }
     return dd_serve_map14_post_slow(c,context,w,DirectCall?nullptr:ret,resource,bytes,output,po,hr,result,stale);
    }
   }
  }
  return dd_serve_map14_slow(c,context,w,DirectCall?nullptr:ret,mr,type,resource,bytes,output,po);
 }

 __attribute__((noinline)) int dd_serve_setters_multi(SeCpu*c,ID3D11DeviceContext*context,unsigned slot,const uint8_t*ret,uint32_t start,uint32_t count,const uint8_t*entries,bool buffers,bool views,bool tileopt_srv){
  if(__builtin_expect(dd_dedup_on&&(slot==7||slot==16||slot==10||slot==26),0)){
   const uint32_t vmask=slot==7?dd_cache.vs_cb_valid:slot==16?dd_cache.ps_cb_valid:slot==10?dd_cache.ps_smp_valid:dd_cache.vs_smp_valid;
   const uint64_t*arr=slot==7?dd_cache.vs_cb:slot==16?dd_cache.ps_cb:slot==10?dd_cache.ps_smp:dd_cache.vs_smp;
   const uint32_t req=((UINT32_C(1)<<count)-1u)<<start;
   if((vmask&req)==req){
    bool same=true;
    for(uint32_t i=0;i<count;++i){if(arr[start+i]!=dd_ld64(entries+(size_t)i*8)){same=false;break;}}
    if(same)return dd_finish_opt(c,ret);
   }
  }
  void*natives[bfl_max_array64];
  ID3D11Resource*srv_res[bfl_max_array64];
  for(uint32_t i=0;i<count;++i){const uint64_t g=dd_ld64(entries+(size_t)i*8);if(!g){natives[i]=nullptr;if(__builtin_expect(tileopt_srv,0))srv_res[i]=nullptr;continue;}
   const int index=bfl_object(g);if(index<0)return SE64_DD_DECLINE;const Object&obj=objects[index];const unsigned r=obj.role;
   if(buffers?!((index>=4&&index<8)||r==18):views?r!=11:r!=14)return SE64_DD_DECLINE;natives[i]=obj.native;
   if(__builtin_expect(tileopt_srv,0))srv_res[i]=static_cast<ID3D11Resource*>(obj.parent);}
  auto*b=reinterpret_cast<ID3D11Buffer*const*>(natives);auto*v=reinterpret_cast<ID3D11ShaderResourceView*const*>(natives);auto*m=reinterpret_cast<ID3D11SamplerState*const*>(natives);
  const bool was_def=tileopt_srv&&tileopt.is_deferred();
  if(__builtin_expect(tileopt_srv,0))tileopt.on_set_gfx_srvs(context,se64_fastdisp::srv_slot_to_stage(slot),start,count,v,srv_res);
  switch(slot){
  case 7:context->VSSetConstantBuffers(start,count,b);break;case 16:context->PSSetConstantBuffers(start,count,b);break;case 22:context->GSSetConstantBuffers(start,count,b);break;
  case 62:context->HSSetConstantBuffers(start,count,b);break;case 66:context->DSSetConstantBuffers(start,count,b);break;case 71:context->CSSetConstantBuffers(start,count,b);break;
  case 8:context->PSSetShaderResources(start,count,v);break;case 25:context->VSSetShaderResources(start,count,v);break;case 31:context->GSSetShaderResources(start,count,v);break;
  case 59:context->HSSetShaderResources(start,count,v);break;case 63:context->DSSetShaderResources(start,count,v);break;case 67:context->CSSetShaderResources(start,count,v);break;
  case 10:context->PSSetSamplers(start,count,m);break;case 26:context->VSSetSamplers(start,count,m);break;case 32:context->GSSetSamplers(start,count,m);break;
  case 61:context->HSSetSamplers(start,count,m);break;case 65:context->DSSetSamplers(start,count,m);break;default:context->CSSetSamplers(start,count,m);break;}
  if(__builtin_expect(was_def&&!tileopt.is_deferred(),0)){dd_cache.ps_srv_valid=0;}
  else if(__builtin_expect(dd_dedup_on&&slot==8,0)){
   for(uint32_t i=0;i<count&&start+i<16u;++i){dd_cache.ps_srv[start+i]=dd_ld64(entries+(size_t)i*8);dd_cache.ps_srv_valid|=(1u<<(start+i));}
  }
  if(__builtin_expect(dd_dedup_on&&(slot==7||slot==16||slot==10||slot==26),0)){
   uint32_t&vmask=slot==7?dd_cache.vs_cb_valid:slot==16?dd_cache.ps_cb_valid:slot==10?dd_cache.ps_smp_valid:dd_cache.vs_smp_valid;
   uint64_t*arr=slot==7?dd_cache.vs_cb:slot==16?dd_cache.ps_cb:slot==10?dd_cache.ps_smp:dd_cache.vs_smp;
   for(uint32_t i=0;i<count;++i)arr[start+i]=dd_ld64(entries+(size_t)i*8);
   vmask|=((UINT32_C(1)<<count)-1u)<<start;
  }
  return dd_finish_opt(c,ret);
 }

 __attribute__((noinline)) int dd_serve_ia18_multi(SeCpu*c,ID3D11DeviceContext*context,SeDdWin64*w,const uint8_t*ret,uint32_t start,uint32_t count,uint64_t array,uint64_t strides,uint64_t offsets){
  if(count>bfl_max_array64)return SE64_DD_DECLINE;
  ID3D11Buffer*natives[bfl_max_array64];UINT s[bfl_max_array64],f[bfl_max_array64];
  unsigned hint=0u;
  const uint8_t*e=se64_dd_span_hint64(w,array,(uint64_t)count*8,&hint);if(!e)return SE64_DD_MISS;
  const uint8_t*se=se64_dd_span_hint64(w,strides,(uint64_t)count*4,&hint);if(!se)return SE64_DD_MISS;
  const uint8_t*of=se64_dd_span_hint64(w,offsets,(uint64_t)count*4,&hint);if(!of)return SE64_DD_MISS;
  for(uint32_t i=0;i<count;++i){__builtin_memcpy(&s[i],se+(size_t)i*4,4);__builtin_memcpy(&f[i],of+(size_t)i*4,4);}
  for(uint32_t i=0;i<count;++i){const uint64_t g=dd_ld64(e+(size_t)i*8);if(!g){natives[i]=nullptr;continue;}const int index=bfl_object(g);if(index<0)return SE64_DD_DECLINE;const Object&obj=objects[index];if(!((index>=4&&index<8)||obj.role==18))return SE64_DD_DECLINE;natives[i]=static_cast<ID3D11Buffer*>(obj.native);}
  context->IASetVertexBuffers(start,count,natives,s,f);
  if(start==0u)dd_cache.scalar_valid&=~64u;
  return dd_finish_opt(c,ret);
 }

 __attribute__((noinline, cold)) int dd_serve_draw12_slow(SeCpu*c,ID3D11DeviceContext*context,unsigned slot,const uint8_t*ret,uint32_t count,uint32_t start,int32_t base_vertex){
  if(__builtin_expect(ge1p_mode>=0&&(ge1p_mode==0||(vp_narrow_known&&!vp_narrow)),1)){
   tileopt.before_draw(context,false);
   if(__builtin_expect(gputime.recording(),0))gputime.on_draw(context,count,1);
   const bool nullps=nullps_pre(context);
   lrz_flip_draw(context,[&]{if(slot==13)context->Draw(count,start);else context->DrawIndexed(count,start,base_vertex);});
   FsxSaved fsx_saved=fsx_pre(context,count);
   if(slot==13)context->Draw(count,start);else context->DrawIndexed(count,start,base_vertex);
   fsx_post(context,fsx_saved);
   if(__builtin_expect(nullps,0)){context->PSSetShader(nullptr,nullptr,0);dd_cache.scalar_valid&=~2u;}
   return dd_finish_opt(c,ret);
  }
  Ge1pSaved ge1p_saved=ge1p_pre(context);
  if(!ge1p_saved.skip){
   tileopt.before_draw(context,ge1p_saved.ds!=nullptr||ge1p_saved.d0_want);
   dseqd0_enter(context,ge1p_saved);
   if(__builtin_expect(gputime.recording(),0))gputime.on_draw(context,count,1);
   const bool nullps=nullps_pre(context);
   zfill_lrz_kill_draw(context,ge1p_saved,[&]{if(slot==13)context->Draw(count,start);else context->DrawIndexed(count,start,base_vertex);});
   lrz_flip_draw(context,[&]{if(slot==13)context->Draw(count,start);else context->DrawIndexed(count,start,base_vertex);});
   FsxSaved fsx_saved=fsx_pre(context,count);
   if(slot==13)context->Draw(count,start);else context->DrawIndexed(count,start,base_vertex);
   fsx_post(context,fsx_saved);
   if(nullps){context->PSSetShader(nullptr,nullptr,0);dd_cache.scalar_valid&=~2u;}
  }
  if(ge1p_saved.ds!=nullptr||ge1p_saved.rs_set)dd_cache.scalar_valid&=~(8u|256u);
  ge1p_post(context,ge1p_saved);
  return dd_finish_opt(c,ret);
 }

 __attribute__((noinline)) int dd_serve_draw20(SeCpu*c,ID3D11DeviceContext*context,unsigned slot,SeDdWin64*w,const uint8_t*ret){
  const uint32_t vertices=(uint32_t)c->r[2],instances=(uint32_t)c->r[8],start=(uint32_t)c->r[9];
  if(vertices>UINT32_C(0x1000000)||instances>UINT32_C(0x1000000))return SE64_DD_DECLINE;
  const uint8_t*sa=se64_dd_span64(w,c->r[4]+(ret?40u:32u),slot==20?16:8);if(!sa)return SE64_DD_MISS; /* se_winarg 4(,5) */
  if(slot==20){const int32_t base_vertex=(int32_t)(uint32_t)dd_ld64(sa);const uint32_t start_instance=(uint32_t)dd_ld64(sa+8);
   if(__builtin_expect(shadowopt.should_skip_draw(),0))return dd_finish_opt(c,ret);++draws;
   if(__builtin_expect(ge1p_mode>=0&&(ge1p_mode==0||(vp_narrow_known&&!vp_narrow)),1)){
    tileopt.before_draw(context,false);
    if(__builtin_expect(gputime.recording(),0))gputime.on_draw(context,vertices,instances);
    const bool nullps=__builtin_expect(!draw_diag_needed(),1)?false:nullps_pre(context);
    context->DrawIndexedInstanced(vertices,instances,start,base_vertex,start_instance);
    if(__builtin_expect(nullps,0)){context->PSSetShader(nullptr,nullptr,0);dd_cache.scalar_valid&=~2u;}
    return dd_finish_opt(c,ret);
   }
   Ge1pSaved ge1p_saved=ge1p_pre(context);
   if(!ge1p_saved.skip){tileopt.before_draw(context,ge1p_saved.ds!=nullptr||ge1p_saved.d0_want);dseqd0_enter(context,ge1p_saved);if(__builtin_expect(gputime.recording(),0))gputime.on_draw(context,vertices,instances);
    const bool nullps=nullps_pre(context);zfill_lrz_kill_draw(context,ge1p_saved,[&]{context->DrawIndexedInstanced(vertices,instances,start,base_vertex,start_instance);});
    context->DrawIndexedInstanced(vertices,instances,start,base_vertex,start_instance);if(nullps){context->PSSetShader(nullptr,nullptr,0);dd_cache.scalar_valid&=~2u;}}
   if(ge1p_saved.ds!=nullptr||ge1p_saved.rs_set)dd_cache.scalar_valid&=~(8u|256u);
   ge1p_post(context,ge1p_saved);}
  else{const uint32_t start_instance=(uint32_t)dd_ld64(sa);
   if(__builtin_expect(shadowopt.should_skip_draw(),0))return dd_finish_opt(c,ret);++draws;
   if(__builtin_expect(ge1p_mode>=0&&(ge1p_mode==0||(vp_narrow_known&&!vp_narrow)),1)){
    tileopt.before_draw(context,false);
    if(__builtin_expect(gputime.recording(),0))gputime.on_draw(context,vertices,instances);
    const bool nullps=__builtin_expect(!draw_diag_needed(),1)?false:nullps_pre(context);
    context->DrawInstanced(vertices,instances,start,start_instance);
    if(__builtin_expect(nullps,0)){context->PSSetShader(nullptr,nullptr,0);dd_cache.scalar_valid&=~2u;}
    return dd_finish_opt(c,ret);
   }
   Ge1pSaved ge1p_saved=ge1p_pre(context);
   if(!ge1p_saved.skip){tileopt.before_draw(context,ge1p_saved.ds!=nullptr||ge1p_saved.d0_want);dseqd0_enter(context,ge1p_saved);if(__builtin_expect(gputime.recording(),0))gputime.on_draw(context,vertices,instances);
    const bool nullps=nullps_pre(context);zfill_lrz_kill_draw(context,ge1p_saved,[&]{context->DrawInstanced(vertices,instances,start,start_instance);});
    context->DrawInstanced(vertices,instances,start,start_instance);if(nullps){context->PSSetShader(nullptr,nullptr,0);dd_cache.scalar_valid&=~2u;}}
   if(ge1p_saved.ds!=nullptr||ge1p_saved.rs_set)dd_cache.scalar_valid&=~(8u|256u);
   ge1p_post(context,ge1p_saved);}
  return dd_finish_opt(c,ret);
 }

 __attribute__((noinline)) int dd_serve_rare(SeCpu*c,ID3D11DeviceContext*context,unsigned slot,SeDdWin64*w,const uint8_t*ret){
  switch(slot){
  case 33:{ /* lean_om33 VERBATIM */
   const uint32_t count=(uint32_t)c->r[2];const uint64_t array=c->r[8],depth_guest=c->r[9];
   if(count>D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT||(count&&!array))return SE64_DD_DECLINE;
   ID3D11RenderTargetView*views[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
   if(count){
    const uint8_t*entries=se64_dd_span64(w,array,(uint64_t)count*8);if(!entries)return SE64_DD_MISS;
    for(uint32_t i=0;i<count;++i){const uint64_t g=dd_ld64(entries+(size_t)i*8);if(!g){views[i]=nullptr;continue;}
     const int index=bfl_object(g);if(index<0||objects[index].role!=10)return SE64_DD_DECLINE;
     views[i]=static_cast<ID3D11RenderTargetView*>(objects[index].native);}
   }
   ID3D11DepthStencilView*depth=nullptr;
   if(depth_guest){const int index=bfl_object(depth_guest);if(index<0||objects[index].role!=13)return SE64_DD_DECLINE;
    depth=static_cast<ID3D11DepthStencilView*>(objects[index].native);}
   dd_cache.ps_srv_valid=0; /* Wave 49: RTV/DSV change can unbind hazardous SRVs */
   dseqd0_track_dsv(depth);
   shadowopt.on_om_set_render_targets(count,count?views:nullptr,depth);
   bool tileopt_srv_ub=false;
   if(__builtin_expect(tileopt.on_om_set_render_targets(context,count,count?views:nullptr,depth,&tileopt_srv_ub),0)){
    if(tileopt.is_deferred())zfill_lrz_reset();
    if(__builtin_expect(gputime.recording()&&!gputime.bound_valid,0))gputime.on_om(context,tileopt.hw_rt_count,tileopt.hw_rt_count?tileopt.hw_rtvs:nullptr,tileopt.hw_dsv);
    return dd_finish_opt(c,ret);
   }
   context->OMSetRenderTargets(count,count?views:nullptr,depth);
   zfill_lrz_reset();
   if(__builtin_expect(gputime.recording(),0))gputime.on_om(context,count,count?views:nullptr,depth);
   return dd_finish_opt(c,ret);
  }
  case 44:case 45:{ /* RSSetViewports (44) / RSSetScissorRects (45) */
   const uint32_t count=(uint32_t)c->r[2];const uint64_t array=c->r[8];
   if(count>D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE||(count&&!array))return SE64_DD_DECLINE;
   const uint32_t size=slot==44?24u:16u;
   const uint8_t*from=nullptr;
   if(count){from=se64_dd_span64(w,array,(uint64_t)count*size);if(!from)return SE64_DD_MISS;}
   if(slot==44){
    if(single_viewport_profile&&count>1)return SE64_DD_DECLINE;
    D3D11_VIEWPORT v[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    if(count)__builtin_memcpy(v,from,(size_t)count*24);
    for(uint32_t i=0;i<count;++i)if(!(v[i].Width>=0&&v[i].Height>=0&&v[i].MinDepth>=0&&v[i].MinDepth<=1&&v[i].MaxDepth>=0&&v[i].MaxDepth<=1))return SE64_DD_DECLINE;
    vp16_apply(v,count);
    context->RSSetViewports(count,count?v:nullptr);vp_narrow_known=true;vp_narrow=(count>0&&v[0].MaxDepth<=0.5f);
    if(__builtin_expect(shadowopt.enabled(),0))shadowopt.on_set_viewports(count,count?v:nullptr);
   }else{
    D3D11_RECT r[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    if(count)__builtin_memcpy(r,from,(size_t)count*16);
    if(__builtin_expect(dd_dedup_on&&count==1u,1)){
     if(__builtin_expect((dd_cache.scalar_valid&512u)&&dd_cache.sc_rect[0]==(int32_t)r[0].left&&
                         dd_cache.sc_rect[1]==(int32_t)r[0].top&&dd_cache.sc_rect[2]==(int32_t)r[0].right&&
                         dd_cache.sc_rect[3]==(int32_t)r[0].bottom,0))
      return dd_finish_opt(c,ret);
     context->RSSetScissorRects(1u,r);
     dd_cache.sc_rect[0]=(int32_t)r[0].left;dd_cache.sc_rect[1]=(int32_t)r[0].top;
     dd_cache.sc_rect[2]=(int32_t)r[0].right;dd_cache.sc_rect[3]=(int32_t)r[0].bottom;
     dd_cache.scalar_valid|=512u;
    }else{
     dd_cache.scalar_valid&=~512u;
     context->RSSetScissorRects(count,count?r:nullptr);
    }
   }
   return dd_finish_opt(c,ret);
  }
  case 50:{ /* ClearRenderTargetView */
   const uint64_t view_guest=c->r[2],source=c->r[8];
   const int view=bfl_object(view_guest);
   if(view<0||objects[view].role!=10||!source)return SE64_DD_DECLINE;
   const uint8_t*data=se64_dd_span64(w,source,16);if(!data)return SE64_DD_MISS;
   float color[4];__builtin_memcpy(color,data,16);
   dd_cache.ps_srv_valid=0;
   context->ClearRenderTargetView(static_cast<ID3D11RenderTargetView*>(objects[view].native),color);
   return dd_finish_opt(c,ret);
  }
  case 53:{ /* ClearDepthStencilView */
   const uint64_t view_guest=c->r[2];const uint32_t flags=(uint32_t)c->r[8];
   uint32_t bits=0;__builtin_memcpy(&bits,&c->xmm[3][0],4);
   float depth=0.0f;__builtin_memcpy(&depth,&bits,4);
   const uint8_t*sa=se64_dd_span64(w,c->r[4]+(ret?40u:32u),8);if(!sa)return SE64_DD_MISS;
   const uint8_t stencil=(uint8_t)dd_ld64(sa);
   const int view=bfl_object(view_guest);
   if(view<0||objects[view].role!=13||!flags||(flags&~UINT32_C(3))||!(depth>=0.0f&&depth<=1.0f))return SE64_DD_DECLINE;
   auto*dsv_clear=static_cast<ID3D11DepthStencilView*>(objects[view].native);
   if(__builtin_expect(shadowopt.on_clear_dsv(dsv_clear),0))return dd_finish_opt(c,ret);
   dd_cache.ps_srv_valid=0;
   tileopt.before_clear_dsv(context,dsv_clear);
   context->ClearDepthStencilView(dsv_clear,flags,depth,stencil);
   zfill_lrz_reset();
   return dd_finish_opt(c,ret);
  }
  case 35:{ /* lean_om35 */
   const uint64_t guest=c->r[2],factor=c->r[8];const uint32_t mask=(uint32_t)c->r[9];
   float f[4]={1,1,1,1};if(factor){const uint8_t*from=se64_dd_span64(w,factor,16);if(!from)return SE64_DD_MISS;__builtin_memcpy(f,from,16);}
   uint32_t fb[4];__builtin_memcpy(fb,f,16);
   if(__builtin_expect(dd_dedup_on&&(dd_cache.scalar_valid&128u)&&dd_cache.blend==guest&&dd_cache.blend_mask==mask&&
                       dd_cache.blend_factor_bits[0]==fb[0]&&dd_cache.blend_factor_bits[1]==fb[1]&&
                       dd_cache.blend_factor_bits[2]==fb[2]&&dd_cache.blend_factor_bits[3]==fb[3],0))
    return dd_finish_opt(c,ret);
   ID3D11BlendState*native=nullptr;
   if(guest){const int index=bfl_object(guest);if(index<0||objects[index].role!=15)return SE64_DD_DECLINE;native=static_cast<ID3D11BlendState*>(objects[index].native);}
   context->OMSetBlendState(native,factor?f:nullptr,mask);
   if(__builtin_expect(dd_dedup_on,1)){dd_cache.blend=guest;dd_cache.blend_mask=mask;__builtin_memcpy(dd_cache.blend_factor_bits,fb,16);dd_cache.scalar_valid|=128u;}
   return dd_finish_opt(c,ret);
  }
  default:{ /* 36: lean_om36 */
   const uint64_t guest=c->r[2];const uint32_t reference=(uint32_t)c->r[8];
   if(__builtin_expect(dd_dedup_on&&dsdiag_mode==0&&!(tileopt.enabled()&&!tileopt.ds_valid)&&(dd_cache.scalar_valid&256u)&&dd_cache.ds==guest&&dd_cache.ds_ref==reference,0))
    return dd_finish_opt(c,ret);
   ID3D11DepthStencilState*native=nullptr;
   if(guest){const int index=bfl_object(guest);if(index<0||objects[index].role!=16)return SE64_DD_DECLINE;native=static_cast<ID3D11DepthStencilState*>(objects[index].native);}
   ID3D11DepthStencilState*eff=dsdiag_map(context,native);
   tileopt.on_om_set_ds_state(eff);
   context->OMSetDepthStencilState(eff,reference);
   if(__builtin_expect(dd_dedup_on,1)){if(dsdiag_mode==0){dd_cache.ds=guest;dd_cache.ds_ref=reference;dd_cache.scalar_valid|=256u;}else dd_cache.scalar_valid&=~256u;}
   return dd_finish_opt(c,ret);
  }
  }
 }

 __attribute__((noinline, cold)) bool dd_serve_upload_cb_miss64(
  ID3D11DeviceContext*context,const Object&obj,unsigned resource,
  const uint8_t*src,uint64_t cbytes,bool is_zero,bool cb_dedup_ok,bool shadowopt_on){
  auto*native=static_cast<ID3D11Buffer*>(obj.native);
  if(__builtin_expect(!shadowopt_on&&dd_dxvk_upload_cb!=nullptr,1)){
   if(__builtin_expect(dd_dxvk_upload_cb(context,native,is_zero?nullptr:src,(uint32_t)cbytes)==0,1)){
    if(__builtin_expect(cb_dedup_ok,1)){
     auto&ce=dd_cache.cb_cache[resource&63u];
     ce.gen=dd_cache.cb_gen;ce.resource=(uint32_t)resource;ce.bytes=(uint32_t)cbytes;ce.is_zero=is_zero?1u:0u;
     if(is_zero)__builtin_memset(ce.data,0,(size_t)cbytes);
     else __builtin_memcpy(ce.data,src,(size_t)cbytes);
    }else{
     dd_cache.invalidate_cb(resource);
    }
    return true;
   }
  }
  D3D11_MAPPED_SUBRESOURCE result{};
  const HRESULT hr=context->Map(native,0,D3D11_MAP_WRITE_DISCARD,0,&result);
  if(__builtin_expect(FAILED(hr)||!result.pData,0)){
   if(SUCCEEDED(hr)&&result.pData)context->Unmap(native,0);
   return false;
  }
  if(is_zero)__builtin_memset(result.pData,0,(size_t)cbytes);
  else __builtin_memcpy(result.pData,src,(size_t)cbytes);
  if(__builtin_expect(shadowopt_on,0))shadowopt.on_cb_unmap(static_cast<const uint8_t*>(result.pData),obj.bytes);
  context->Unmap(native,0);
  if(__builtin_expect(cb_dedup_ok,1)){
   auto&ce=dd_cache.cb_cache[resource&63u];
   ce.gen=dd_cache.cb_gen;ce.resource=(uint32_t)resource;ce.bytes=(uint32_t)cbytes;ce.is_zero=is_zero?1u:0u;
   if(is_zero)__builtin_memset(ce.data,0,(size_t)cbytes);
   else __builtin_memcpy(ce.data,src,(size_t)cbytes);
  }else{
   dd_cache.invalidate_cb(resource);
  }
  return true;
 }

 __attribute__((noinline, cold)) int dd_serve_batch_map_cold64(
  SeCpu*c,ID3D11DeviceContext*context,SeDdWin64*w,uint8_t mr,const SeDdBatchOp64&op){
  if(__builtin_expect((mr&3u)!=3u,0))return -1;
  const uint32_t type=(uint32_t)op.a2;
  const uint64_t output=op.a3;
  if((type!=D3D11_MAP_WRITE_DISCARD&&type!=D3D11_MAP_WRITE_NO_OVERWRITE)||!output)return -1;
  const int resource=bfl_object(op.a1);
  if(resource<0)return -1;
  Object&obj=objects[resource];
  if(obj.role!=18||!(obj.tf_flags&1)||(type==D3D11_MAP_WRITE_NO_OVERWRITE&&!(obj.tf_flags&2)))return -1;
  const uint64_t bytes=obj.bytes;
  if(!bytes||bytes>SE_D3D11_GUEST_MAP_MAX_BYTES||obj.map_count!=1u)return -1;
  uint8_t*const po=se64_dd_span_rw64(w,output,16);
  if(!po)return -2;
  dd_cache.invalidate_cb((unsigned)resource);
  const unsigned char sh=obj.stale_hint,wh=obj.window_hint;
  int stale=-1;
  if(sh&&sh<=SE_D3D11_GUEST_MAP_WINDOWS&&maps[sh-1].resource&&maps[sh-1].resource_slot==(unsigned)resource)stale=(int)(sh-1);
  else if(wh&&wh<=SE_D3D11_GUEST_MAP_WINDOWS&&maps[wh-1].resource&&maps[wh-1].resource_slot==(unsigned)resource)stale=(int)(wh-1);
  if(__builtin_expect(stale<0,0))return -1;
  Mapped&m=maps[stale];
  auto*native=static_cast<ID3D11Buffer*>(obj.native);
  if(__builtin_expect(m.subresource||!m.stale||m.resource!=(void*)native||m.bytes!=bytes,0))return -1;
  if(__builtin_expect(!m.chunked&&!se64_dd_span_rw_hint64(w,(uint64_t)(uintptr_t)m.data,bytes,&dd_chunk_win_hint),0))return -2;
  D3D11_MAPPED_SUBRESOURCE result{};
  const HRESULT hr=__builtin_expect((mr&4u)!=0u,1)
   ?context->Map(native,0,(D3D11_MAP)type,0,&result)
   :guest_map(c,context,native,0,type,0,"buffer",D3D11_USAGE_DYNAMIC,D3D11_CPU_ACCESS_WRITE,0,(UINT)bytes,1,DXGI_FORMAT_UNKNOWN,&result);
  if(__builtin_expect(FAILED(hr)||!result.pData,0)){
   if(SUCCEEDED(hr)&&result.pData)context->Unmap(native,0);
   return -1;
  }
  const uint64_t got=(uint64_t)(uintptr_t)result.pData;
  if(got==(uint64_t)(uintptr_t)m.data){
   if(__builtin_expect(m.chunked&&!se64_dd_span_rw_hint64(w,got,bytes,&dd_chunk_win_hint),0)){
    context->Unmap(native,0);
    return -1;
   }
   map_slot_revive((unsigned)stale);
   obj.window_hint=(unsigned char)(stale+1);
  }else if(__builtin_expect(m.chunked&&se_d3d11_chunk_registered64(&map_chunks,got,bytes)&&se64_dd_span_rw_hint64(w,got,bytes,&dd_chunk_win_hint)!=nullptr,1)){
   m.data=static_cast<uint8_t*>(result.pData);m.bytes=bytes;m.stale=false;m.unmapped_at=0;
   m.no_overwrite=(obj.tf_flags&2)!=0;
   if(obj.stale_hint==stale+1)obj.stale_hint=0;
   obj.window_hint=(unsigned char)(stale+1);
   se_d3d11_chunk_served64(&map_chunks);
  }else{
   context->Unmap(native,0);
   return -1;
  }
  dd_st64(po,got);dd_st32(po+8,result.RowPitch);dd_st32(po+12,result.DepthPitch);
  return 0;
 }

 /* Wave 39+41+69+74 (bfdd38+dxvk73): Fused multi-call direct D3D11 batch executor (SE64_DD_SLOT_BATCH64=120).
  * When dd_dxvk_exec_batch is present, batches resolved native DXVK cmds and executes them under 1 single
  * cross-DSO call + 1 LockContext, fusing CB invalidations directly into each draw's EmitCs! */
 __attribute__((noinline)) int dd_serve_batch64(SeCpu*c,ID3D11DeviceContext*context,SeDdWin64*w){
  w->carry[0]=0;w->carry[1]=0;
  if(__builtin_expect(!dd_batch_on,0)){c->r[0]=0;return 0;}
  const uint64_t batch_va=c->r[2];
  const uint32_t nops=(uint32_t)c->r[8];
  if(__builtin_expect(!batch_va||!nops||nops>SE64_DD_BATCH_MAX_OPS,0)){c->r[0]=0;return 0;}
  const uint8_t*raw=se64_dd_span64(w,batch_va,(uint64_t)nops*sizeof(SeDdBatchOp64));
  if(__builtin_expect(!raw,0)){c->r[0]=0;return SE64_DD_MISS;}
  const uint8_t dd_on=dd_dedup_on;
  const bool tileopt_on=tileopt.enabled();
  const bool shadowopt_on=shadowopt.enabled();
  const DdDxvkExecBatchFn exec_batch=dd_dxvk_exec_batch;
  uint8_t mr=dd_map_ready;
  if(__builtin_expect(!(mr&0x80u),0))mr=dd_map_ready_resolve64();
  const bool aligned8=(((uintptr_t)raw&7u)==0u);
  const SeDdBatchOp64*const ops_p=aligned8?reinterpret_cast<const SeDdBatchOp64*>(raw):nullptr;
  const uint64_t w_lo0=w->n?w->lo[0]:0u,w_sz0=w->n?w->size[0]:0u;
  uint32_t done=0u,maps_done=0u,unmaps_done=0u;
  uint32_t flushed_done=0u,flushed_maps=0u,flushed_unmaps=0u,pending_draws=0u,ncmd=0u;
  Se64DxvkCmd64 dxvk_cmds[SE64_DD_BATCH_MAX_OPS];
  uint16_t dxvk_end_done[SE64_DD_BATCH_MAX_OPS];
  uint16_t dxvk_end_maps[SE64_DD_BATCH_MAX_OPS];
  uint16_t dxvk_end_unmaps[SE64_DD_BATCH_MAX_OPS];
  auto flush_dxvk=[&]()->bool{
   if(!ncmd)return true;
   const int got=exec_batch(context,dxvk_cmds,ncmd);
   if(__builtin_expect(got==(int)ncmd,1)){
    draws+=pending_draws;pending_draws=0u;
    ncmd=0u;flushed_done=done;flushed_maps=maps_done;flushed_unmaps=unmaps_done;
    return true;
   }
   dd_cache.invalidate();
   if(got>0&&(uint32_t)got<ncmd){
    uint32_t ed=0u;
    for(uint32_t q=0u;q<(uint32_t)got;++q)if(dxvk_cmds[q].kind==SE64_DXVK_CMD_IB_VB0_DRAW)++ed;
    draws+=ed;
    done=dxvk_end_done[(uint32_t)got-1u];
    maps_done=dxvk_end_maps[(uint32_t)got-1u];
    unmaps_done=dxvk_end_unmaps[(uint32_t)got-1u];
   }else{
    done=flushed_done;maps_done=flushed_maps;unmaps_done=flushed_unmaps;
   }
   pending_draws=0u;ncmd=0u;
   return false;
  };
  int miss_first=0;
  for(uint32_t i=0u;i<nops;++i){
   SeDdBatchOp64 op_tmp;
   const SeDdBatchOp64*opp;
   if(__builtin_expect(ops_p!=nullptr,1)){opp=ops_p+i;}
   else{__builtin_memcpy(&op_tmp,raw+(size_t)i*sizeof(SeDdBatchOp64),sizeof(SeDdBatchOp64));opp=&op_tmp;}
   const SeDdBatchOp64&op=*opp;
   switch(op.kind){
   case SE64_DD_BOP_MAP:{
    if(ncmd&&!flush_dxvk())goto done_batch;
    const int mrc=dd_serve_batch_map_cold64(c,context,w,mr,op);
    if(__builtin_expect(mrc!=0,0)){if(mrc==-2&&done==0u)miss_first=1;goto stop_batch;}
    ++maps_done;
    break;
   }
   case SE64_DD_BOP_UNMAP:{
    if(ncmd&&!flush_dxvk())goto done_batch;
    if(__builtin_expect(!(mr&1u),0))goto stop_batch;
    const int resource=bfl_object(op.a1);
    if(resource<0)goto stop_batch;
    const Object&obj=objects[resource];
    if(obj.role!=18)goto stop_batch;
    const uint32_t sub=(uint32_t)op.a2;
    const int k=window_of((unsigned)resource);
    if(k<0||sub!=maps[k].subresource||obj.native!=maps[k].resource||(void*)context!=maps[k].context)goto stop_batch;
    if(__builtin_expect(shadowopt_on,0))shadowopt.on_cb_unmap(maps[k].data,maps[k].bytes);
    maps[k].context->Unmap(maps[k].resource,maps[k].subresource);
    map_slot_mark_stale((unsigned)k);
    ++unmaps_done;
    break;
   }
   case SE64_DD_BOP_VSCB1:{
    const uint32_t start=(uint32_t)op.a1;const uint64_t g=op.a2;
    if(start>=D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT)goto stop_batch;
    if(__builtin_expect(dd_on&&(dd_cache.vs_cb_valid&(1u<<start))&&dd_cache.vs_cb[start]==g,1))break;
    ID3D11Buffer*nat=nullptr;
    if(g){const int idx=bfl_object(g);if(idx<0)goto stop_batch;const Object&obj=objects[idx];if(!((idx>=4&&idx<8)||obj.role==18))goto stop_batch;nat=static_cast<ID3D11Buffer*>(obj.native);}
    if(__builtin_expect(exec_batch!=nullptr,1)){
     Se64DxvkCmd64&dc=dxvk_cmds[ncmd];dc.kind=SE64_DXVK_CMD_VSCB1;dc.u0=start;dc.p0=nat;
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     context->VSSetConstantBuffers(start,1u,&nat);
    }
    if(__builtin_expect(dd_on,1)){dd_cache.vs_cb[start]=g;dd_cache.vs_cb_valid|=(1u<<start);}
    break;
   }
   case SE64_DD_BOP_PSCB1:{
    const uint32_t start=(uint32_t)op.a1;const uint64_t g=op.a2;
    if(start>=D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT)goto stop_batch;
    if(__builtin_expect(dd_on&&(dd_cache.ps_cb_valid&(1u<<start))&&dd_cache.ps_cb[start]==g,1))break;
    ID3D11Buffer*nat=nullptr;
    if(g){const int idx=bfl_object(g);if(idx<0)goto stop_batch;const Object&obj=objects[idx];if(!((idx>=4&&idx<8)||obj.role==18))goto stop_batch;nat=static_cast<ID3D11Buffer*>(obj.native);}
    if(__builtin_expect(exec_batch!=nullptr,1)){
     Se64DxvkCmd64&dc=dxvk_cmds[ncmd];dc.kind=SE64_DXVK_CMD_PSCB1;dc.u0=start;dc.p0=nat;
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     context->PSSetConstantBuffers(start,1u,&nat);
    }
    if(__builtin_expect(dd_on,1)){dd_cache.ps_cb[start]=g;dd_cache.ps_cb_valid|=(1u<<start);}
    break;
   }
   case SE64_DD_BOP_IB:{
    const uint64_t g=op.a1;const uint32_t fmt=(uint32_t)op.a2,off=(uint32_t)op.a3;
    const bool ib_hit=dd_on&&(dd_cache.scalar_valid&32u)&&dd_cache.ib==g&&dd_cache.ib_fmt==fmt&&dd_cache.ib_off==off;
    /* Wave 72+74: fuse [IB, VB0, DRAW_IDX] or [IB, DRAW_IDX] into 1 DXVK cmd (or 1 fused call)! */
    if(__builtin_expect(ops_p!=nullptr&&(exec_batch!=nullptr||dd_dxvk_fused_draw!=nullptr)&&!shadowopt_on,1)){
     const bool has_vb_draw=(i+2u<nops&&ops_p[i+1u].kind==SE64_DD_BOP_VB0&&ops_p[i+2u].kind==SE64_DD_BOP_DRAW_IDX);
     const bool has_draw=(!has_vb_draw&&i+1u<nops&&ops_p[i+1u].kind==SE64_DD_BOP_DRAW_IDX);
     if(__builtin_expect(has_vb_draw||has_draw,1)){
      const SeDdBatchOp64&dop=ops_p[has_vb_draw?(i+2u):(i+1u)];
      const uint32_t cnt=(uint32_t)dop.a1,dstart=(uint32_t)dop.a2;const int32_t bv=(int32_t)(uint32_t)dop.a3;
      if(__builtin_expect(cnt<=UINT32_C(0x1000000)&&ge1p_mode>=0&&(ge1p_mode==0||(vp_narrow_known&&!vp_narrow))&&!draw_diag_needed(),1)){
       bool ok=true;
       ID3D11Buffer*ib_nat=nullptr;
       if(!ib_hit&&g){
        const int idx=bfl_object(g);
        if(idx<0){ok=false;}
        else{const Object&obj=objects[idx];if(!((idx>=4&&idx<8)||obj.role==18)||(fmt!=DXGI_FORMAT_R16_UINT&&fmt!=DXGI_FORMAT_R32_UINT))ok=false;else ib_nat=static_cast<ID3D11Buffer*>(obj.native);}
       }
       bool vb_hit=true;
       uint64_t vg=0;UINT vs0=0,vf0=0;ID3D11Buffer*vb_nat=nullptr;
       if(ok&&has_vb_draw){
        const SeDdBatchOp64&vop=ops_p[i+1u];
        vg=vop.a1;vs0=(UINT)vop.a2;vf0=(UINT)vop.a3;
        vb_hit=dd_on&&(dd_cache.scalar_valid&64u)&&dd_cache.vb0==vg&&dd_cache.vb0_stride==vs0&&dd_cache.vb0_off==vf0;
        if(!vb_hit&&vg){
         const int idx=bfl_object(vg);
         if(idx<0){ok=false;}
         else{const Object&obj=objects[idx];if(!((idx>=4&&idx<8)||obj.role==18))ok=false;else vb_nat=static_cast<ID3D11Buffer*>(obj.native);}
        }
       }
       if(__builtin_expect(ok,1)){
        const uint32_t flags=(ib_hit?0u:1u)|(vb_hit?0u:2u);
        const uint32_t adv=has_vb_draw?2u:1u;
        if(__builtin_expect(exec_batch!=nullptr,1)){
         if(__builtin_expect((tileopt_on&&tileopt.is_deferred())||gputime.recording(),0)){
          if(ncmd&&!flush_dxvk())goto done_batch;
          tileopt.before_draw(context,false);
          if(gputime.recording())gputime.on_draw(context,cnt,1);
         }
         dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_IB_VB0_DRAW,flags|(fmt<<8),off,vs0,vf0,cnt,dstart,bv,ib_nat,vb_nat};
         dxvk_end_done[ncmd]=(uint16_t)(i+adv+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
         ++pending_draws;
         if(__builtin_expect(dd_on,1)){
          if(!ib_hit){dd_cache.ib=g;dd_cache.ib_fmt=fmt;dd_cache.ib_off=off;dd_cache.scalar_valid|=32u;}
          if(has_vb_draw&&!vb_hit){dd_cache.vb0=vg;dd_cache.vb0_stride=vs0;dd_cache.vb0_off=vf0;dd_cache.scalar_valid|=64u;}
         }
         i+=adv;done+=adv;
         break;
        }
        tileopt.before_draw(context,false);
        if(__builtin_expect(gputime.recording(),0))gputime.on_draw(context,cnt,1);
        if(__builtin_expect(dd_dxvk_fused_draw(context,flags,ib_nat,(DXGI_FORMAT)fmt,off,vb_nat,vs0,vf0,cnt,dstart,bv)==0,1)){
         if(__builtin_expect(dd_on,1)){
          if(!ib_hit){dd_cache.ib=g;dd_cache.ib_fmt=fmt;dd_cache.ib_off=off;dd_cache.scalar_valid|=32u;}
          if(has_vb_draw&&!vb_hit){dd_cache.vb0=vg;dd_cache.vb0_stride=vs0;dd_cache.vb0_off=vf0;dd_cache.scalar_valid|=64u;}
         }
         ++draws;
         i+=adv;done+=adv;
         break;
        }
       }
      }
     }
    }
    if(__builtin_expect(ib_hit,0))break;
    ID3D11Buffer*nat=nullptr;
    if(g){const int idx=bfl_object(g);if(idx<0)goto stop_batch;const Object&obj=objects[idx];if(!((idx>=4&&idx<8)||obj.role==18))goto stop_batch;if(fmt!=DXGI_FORMAT_R16_UINT&&fmt!=DXGI_FORMAT_R32_UINT)goto stop_batch;nat=static_cast<ID3D11Buffer*>(obj.native);}
    if(__builtin_expect(exec_batch!=nullptr,1)){
     dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_IB,fmt,off,0,0,0,0,0,nat,nullptr};
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     context->IASetIndexBuffer(nat,(DXGI_FORMAT)fmt,off);
    }
    if(__builtin_expect(dd_on,1)){dd_cache.ib=g;dd_cache.ib_fmt=fmt;dd_cache.ib_off=off;dd_cache.scalar_valid|=32u;}
    break;
   }
   case SE64_DD_BOP_VB0:{
    const uint64_t g=op.a1;UINT s0=(UINT)op.a2,f0=(UINT)op.a3;
    const bool vb_hit=dd_on&&(dd_cache.scalar_valid&64u)&&dd_cache.vb0==g&&dd_cache.vb0_stride==s0&&dd_cache.vb0_off==f0;
    if(__builtin_expect(ops_p!=nullptr&&(exec_batch!=nullptr||dd_dxvk_fused_draw!=nullptr)&&!shadowopt_on&&i+1u<nops&&ops_p[i+1u].kind==SE64_DD_BOP_DRAW_IDX,1)){
     const SeDdBatchOp64&dop=ops_p[i+1u];
     const uint32_t cnt=(uint32_t)dop.a1,dstart=(uint32_t)dop.a2;const int32_t bv=(int32_t)(uint32_t)dop.a3;
     if(__builtin_expect(cnt<=UINT32_C(0x1000000)&&ge1p_mode>=0&&(ge1p_mode==0||(vp_narrow_known&&!vp_narrow))&&!draw_diag_needed(),1)){
      bool ok=true;ID3D11Buffer*vb_nat=nullptr;
      if(!vb_hit&&g){
       const int idx=bfl_object(g);
       if(idx<0){ok=false;}
       else{const Object&obj=objects[idx];if(!((idx>=4&&idx<8)||obj.role==18))ok=false;else vb_nat=static_cast<ID3D11Buffer*>(obj.native);}
      }
      if(__builtin_expect(ok,1)){
       const uint32_t flags=vb_hit?0u:2u;
       if(__builtin_expect(exec_batch!=nullptr,1)){
        if(__builtin_expect((tileopt_on&&tileopt.is_deferred())||gputime.recording(),0)){
         if(ncmd&&!flush_dxvk())goto done_batch;
         tileopt.before_draw(context,false);
         if(gputime.recording())gputime.on_draw(context,cnt,1);
        }
        dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_IB_VB0_DRAW,flags,0,s0,f0,cnt,dstart,bv,nullptr,vb_nat};
        dxvk_end_done[ncmd]=(uint16_t)(i+2u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
        ++pending_draws;
        if(__builtin_expect(dd_on&&!vb_hit,1)){dd_cache.vb0=g;dd_cache.vb0_stride=s0;dd_cache.vb0_off=f0;dd_cache.scalar_valid|=64u;}
        i+=1u;done+=1u;
        break;
       }
       tileopt.before_draw(context,false);
       if(__builtin_expect(gputime.recording(),0))gputime.on_draw(context,cnt,1);
       if(__builtin_expect(dd_dxvk_fused_draw(context,flags,nullptr,DXGI_FORMAT_UNKNOWN,0,vb_nat,s0,f0,cnt,dstart,bv)==0,1)){
        if(__builtin_expect(dd_on&&!vb_hit,1)){dd_cache.vb0=g;dd_cache.vb0_stride=s0;dd_cache.vb0_off=f0;dd_cache.scalar_valid|=64u;}
        ++draws;
        i+=1u;done+=1u;
        break;
       }
      }
     }
    }
    if(__builtin_expect(vb_hit,0))break;
    ID3D11Buffer*nat=nullptr;
    if(g){const int idx=bfl_object(g);if(idx<0)goto stop_batch;const Object&obj=objects[idx];if(!((idx>=4&&idx<8)||obj.role==18))goto stop_batch;nat=static_cast<ID3D11Buffer*>(obj.native);}
    if(__builtin_expect(exec_batch!=nullptr,1)){
     dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_VB0,s0,f0,0,0,0,0,0,nat,nullptr};
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     context->IASetVertexBuffers(0u,1u,&nat,&s0,&f0);
    }
    if(__builtin_expect(dd_on,1)){dd_cache.vb0=g;dd_cache.vb0_stride=s0;dd_cache.vb0_off=f0;dd_cache.scalar_valid|=64u;}
    break;
   }
   case SE64_DD_BOP_DRAW_IDX:{
    const uint32_t cnt=(uint32_t)op.a1,start=(uint32_t)op.a2;const int32_t bv=(int32_t)(uint32_t)op.a3;
    if(cnt>UINT32_C(0x1000000))goto stop_batch;
    if(__builtin_expect(shadowopt.should_skip_draw(),0))break;
    if(__builtin_expect(!(ge1p_mode>=0&&(ge1p_mode==0||(vp_narrow_known&&!vp_narrow))&&!draw_diag_needed()),0))goto stop_batch;
    if(__builtin_expect(exec_batch!=nullptr,1)){
     if(__builtin_expect((tileopt_on&&tileopt.is_deferred())||gputime.recording(),0)){
      if(ncmd&&!flush_dxvk())goto done_batch;
      tileopt.before_draw(context,false);
      if(gputime.recording())gputime.on_draw(context,cnt,1);
     }
     dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_IB_VB0_DRAW,0u,0,0,0,cnt,start,bv,nullptr,nullptr};
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
     ++pending_draws;
     break;
    }
    ++draws;
    tileopt.before_draw(context,false);
    if(__builtin_expect(gputime.recording(),0))gputime.on_draw(context,cnt,1);
    context->DrawIndexed(cnt,start,bv);
    break;
   }
   case SE64_DD_BOP_VS_SH:{
    const uint64_t sh=op.a1;
    if(__builtin_expect(dd_on&&(dd_cache.scalar_valid&1u)&&dd_cache.vs_sh==sh,0))break;
    ID3D11VertexShader*nat=nullptr;
    if(sh){const int idx=bfl_object(sh);if(idx<0||objects[idx].role!=21u)goto stop_batch;nat=static_cast<ID3D11VertexShader*>(objects[idx].native);}
    if(__builtin_expect(exec_batch!=nullptr,1)){
     dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_VS_SH,0,0,0,0,0,0,0,nat,nullptr};
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     context->VSSetShader(nat,nullptr,0);
    }
    if(__builtin_expect(dd_on,1)){dd_cache.vs_sh=sh;dd_cache.scalar_valid|=1u;}
    break;
   }
   case SE64_DD_BOP_PS_SH:{
    const uint64_t sh=op.a1;
    if(__builtin_expect(dd_on&&(dd_cache.scalar_valid&2u)&&dd_cache.ps_sh==sh,0))break;
    ID3D11PixelShader*nat=nullptr;
    if(sh){const int idx=bfl_object(sh);if(idx<0||objects[idx].role!=22u)goto stop_batch;nat=static_cast<ID3D11PixelShader*>(objects[idx].native);}
    if(__builtin_expect(exec_batch!=nullptr,1)){
     dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_PS_SH,0,0,0,0,0,0,0,nat,nullptr};
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     context->PSSetShader(nat,nullptr,0);
    }
    if(__builtin_expect(dd_on,1)){dd_cache.ps_sh=sh;dd_cache.scalar_valid|=2u;}
    break;
   }
   case SE64_DD_BOP_PSSMP1:{
    const uint32_t start=(uint32_t)op.a1;const uint64_t g=op.a2;
    if(start>=D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT)goto stop_batch;
    if(__builtin_expect(dd_on&&(dd_cache.ps_smp_valid&(1u<<start))&&dd_cache.ps_smp[start]==g,1))break;
    ID3D11SamplerState*nat0=nullptr;
    if(g){const int idx=bfl_object(g);if(idx<0||objects[idx].role!=14u)goto stop_batch;nat0=static_cast<ID3D11SamplerState*>(objects[idx].native);}
    if(__builtin_expect(exec_batch!=nullptr,1)){
     Se64DxvkCmd64&dc=dxvk_cmds[ncmd];dc.kind=SE64_DXVK_CMD_PSSMP1;dc.u0=start;dc.p0=nat0;
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
     if(__builtin_expect(dd_on,1)){dd_cache.ps_smp[start]=g;dd_cache.ps_smp_valid|=(1u<<start);}
     break;
    }
    ID3D11SamplerState*nats[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];
    uint64_t gs[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];
    nats[0]=nat0;gs[0]=g;
    uint32_t run=1u;
    while(ops_p&&i+run<nops&&start+run<D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT){
     const SeDdBatchOp64&nx=ops_p[i+run];
     if(nx.kind!=SE64_DD_BOP_PSSMP1||(uint32_t)nx.a1!=start+run)break;
     const uint64_t ng=nx.a2;
     if(dd_on&&(dd_cache.ps_smp_valid&(1u<<(start+run)))&&dd_cache.ps_smp[start+run]==ng)break;
     ID3D11SamplerState*nn=nullptr;
     if(ng){const int idx=bfl_object(ng);if(idx<0||objects[idx].role!=14u)break;nn=static_cast<ID3D11SamplerState*>(objects[idx].native);}
     nats[run]=nn;gs[run]=ng;++run;
    }
    context->PSSetSamplers(start,run,nats);
    if(__builtin_expect(dd_on,1)){
     for(uint32_t k=0u;k<run;++k){dd_cache.ps_smp[start+k]=gs[k];dd_cache.ps_smp_valid|=(1u<<(start+k));}
    }
    i+=run-1u;done+=run-1u;
    break;
   }
   case SE64_DD_BOP_PSSRV1:{
    const uint32_t start=(uint32_t)op.a1;const uint64_t g=op.a2;
    if(start>=D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT)goto stop_batch;
    if(__builtin_expect(dd_on&&start<16u&&(dd_cache.ps_srv_valid&(1u<<start))&&dd_cache.ps_srv[start]==g,1))break;
    ID3D11ShaderResourceView*nat0=nullptr;ID3D11Resource*sr0=nullptr;
    if(g){const int idx=bfl_object(g);if(idx<0||objects[idx].role!=11u)goto stop_batch;const Object&obj=objects[idx];nat0=static_cast<ID3D11ShaderResourceView*>(obj.native);if(__builtin_expect(tileopt_on,0))sr0=static_cast<ID3D11Resource*>(obj.parent);}
    if(__builtin_expect(exec_batch!=nullptr,1)){
     const bool was_def=tileopt_on&&tileopt.is_deferred();
     if(__builtin_expect(tileopt_on,0)){
      if(__builtin_expect(was_def,0)&&ncmd&&!flush_dxvk())goto done_batch;
      if(__builtin_expect(start<16u,1))tileopt.on_set_ps_srvs_fast(context,start,1u,&nat0,&sr0);
      else tileopt.on_set_gfx_srvs(context,se64_fastdisp::srv_slot_to_stage(8),start,1u,&nat0,&sr0);
     }
     Se64DxvkCmd64&dc=dxvk_cmds[ncmd];dc.kind=SE64_DXVK_CMD_PSSRV1;dc.u0=start;dc.p0=nat0;
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
     if(__builtin_expect(was_def&&!tileopt.is_deferred(),0)){dd_cache.ps_srv_valid=0;}
     else if(__builtin_expect(dd_on&&start<16u,1)){dd_cache.ps_srv[start]=g;dd_cache.ps_srv_valid|=(1u<<start);}
     break;
    }
    ID3D11ShaderResourceView*nats[16];ID3D11Resource*sres[16];uint64_t gs[16];
    nats[0]=nat0;sres[0]=sr0;gs[0]=g;
    uint32_t run=1u;
    while(ops_p&&run<16u&&i+run<nops&&start+run<D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT){
     const SeDdBatchOp64&nx=ops_p[i+run];
     if(nx.kind!=SE64_DD_BOP_PSSRV1||(uint32_t)nx.a1!=start+run)break;
     const uint64_t ng=nx.a2;
     if(dd_on&&start+run<16u&&(dd_cache.ps_srv_valid&(1u<<(start+run)))&&dd_cache.ps_srv[start+run]==ng)break;
     ID3D11ShaderResourceView*nn=nullptr;ID3D11Resource*nsr=nullptr;
     if(ng){const int idx=bfl_object(ng);if(idx<0||objects[idx].role!=11u)break;const Object&obj=objects[idx];nn=static_cast<ID3D11ShaderResourceView*>(obj.native);if(__builtin_expect(tileopt_on,0))nsr=static_cast<ID3D11Resource*>(obj.parent);}
     nats[run]=nn;sres[run]=nsr;gs[run]=ng;++run;
    }
    const bool was_def=tileopt_on&&tileopt.is_deferred();
    if(__builtin_expect(tileopt_on,0)){
     if(__builtin_expect(start+run<=16u,1))tileopt.on_set_ps_srvs_fast(context,start,run,nats,sres);
     else tileopt.on_set_gfx_srvs(context,se64_fastdisp::srv_slot_to_stage(8),start,run,nats,sres);
    }
    context->PSSetShaderResources(start,run,nats);
    if(__builtin_expect(was_def&&!tileopt.is_deferred(),0)){dd_cache.ps_srv_valid=0;}
    else if(__builtin_expect(dd_on,1)){
     for(uint32_t k=0u;k<run;++k){if(start+k<16u){dd_cache.ps_srv[start+k]=gs[k];dd_cache.ps_srv_valid|=(1u<<(start+k));}}
    }
    i+=run-1u;done+=run-1u;
    break;
   }
   case SE64_DD_BOP_IL:{
    const uint64_t g=op.a1;
    if(__builtin_expect(dd_on&&(dd_cache.scalar_valid&4u)&&dd_cache.il==g,1))break;
    ID3D11InputLayout*nat=nullptr;
    if(g){const int idx=bfl_object(g);if(idx<0||objects[idx].role!=26u)goto stop_batch;nat=static_cast<ID3D11InputLayout*>(objects[idx].native);}
    if(__builtin_expect(exec_batch!=nullptr,1)){
     dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_IL,0,0,0,0,0,0,0,nat,nullptr};
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     context->IASetInputLayout(nat);
    }
    if(__builtin_expect(dd_on,1)){dd_cache.il=g;dd_cache.scalar_valid|=4u;}
    break;
   }
   case SE64_DD_BOP_TOPO:{
    const uint32_t topo=(uint32_t)op.a1;
    if(!topo||topo>D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ)goto stop_batch;
    if(__builtin_expect(dd_on&&(dd_cache.scalar_valid&16u)&&dd_cache.topo==topo,1))break;
    if(__builtin_expect(exec_batch!=nullptr,1)){
     dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_TOPO,topo,0,0,0,0,0,0,nullptr,nullptr};
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     context->IASetPrimitiveTopology((D3D11_PRIMITIVE_TOPOLOGY)topo);
    }
    if(__builtin_expect(dd_on,1)){dd_cache.topo=topo;dd_cache.scalar_valid|=16u;}
    break;
   }
   case SE64_DD_BOP_RS:{
    const uint64_t g=op.a1;
    if(__builtin_expect(dd_on&&(dd_cache.scalar_valid&8u)&&dd_cache.rs==g,1))break;
    ID3D11RasterizerState*nat=nullptr;
    if(g){const int idx=bfl_object(g);if(idx<0||objects[idx].role!=17u)goto stop_batch;nat=static_cast<ID3D11RasterizerState*>(objects[idx].native);}
    if(__builtin_expect(exec_batch!=nullptr,1)){
     dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_RS,0,0,0,0,0,0,0,nat,nullptr};
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     context->RSSetState(nat);
    }
    if(__builtin_expect(dd_on,1)){dd_cache.rs=g;dd_cache.scalar_valid|=8u;}
    break;
   }
   case SE64_DD_BOP_BLEND:{
    const uint64_t g=op.a1,factor=op.a2;const uint32_t mask=(uint32_t)op.a3;
    float f[4]={1,1,1,1};
    if(factor){const uint8_t*from=se64_dd_span64(w,factor,16);if(!from){if(done==0u)miss_first=1;goto stop_batch;}__builtin_memcpy(f,from,16);}
    uint32_t fb[4];__builtin_memcpy(fb,f,16);
    if(__builtin_expect(dd_on&&(dd_cache.scalar_valid&128u)&&dd_cache.blend==g&&dd_cache.blend_mask==mask&&
                        dd_cache.blend_factor_bits[0]==fb[0]&&dd_cache.blend_factor_bits[1]==fb[1]&&
                        dd_cache.blend_factor_bits[2]==fb[2]&&dd_cache.blend_factor_bits[3]==fb[3],1))break;
    ID3D11BlendState*nat=nullptr;
    if(g){const int idx=bfl_object(g);if(idx<0||objects[idx].role!=15u)goto stop_batch;nat=static_cast<ID3D11BlendState*>(objects[idx].native);}
    if(__builtin_expect(exec_batch!=nullptr,1)){
     dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_BLEND,fb[0],fb[1],fb[2],fb[3],mask,factor?1u:0u,0,nat,nullptr};
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     context->OMSetBlendState(nat,factor?f:nullptr,mask);
    }
    if(__builtin_expect(dd_on,1)){dd_cache.blend=g;dd_cache.blend_mask=mask;__builtin_memcpy(dd_cache.blend_factor_bits,fb,16);dd_cache.scalar_valid|=128u;}
    break;
   }
   case SE64_DD_BOP_DS:{
    const uint64_t g=op.a1;const uint32_t ref=(uint32_t)op.a2;
    if(__builtin_expect(dsdiag_mode<0,0))(void)dsdiag_map(context,nullptr);
    if(__builtin_expect(dsdiag_mode!=0,0))goto stop_batch;
    if(__builtin_expect(dd_on&&!(tileopt_on&&!tileopt.ds_valid)&&(dd_cache.scalar_valid&256u)&&dd_cache.ds==g&&dd_cache.ds_ref==ref,1))break;
    ID3D11DepthStencilState*nat=nullptr;
    if(g){const int idx=bfl_object(g);if(idx<0||objects[idx].role!=16u)goto stop_batch;nat=static_cast<ID3D11DepthStencilState*>(objects[idx].native);}
    tileopt.on_om_set_ds_state(nat);
    if(__builtin_expect(exec_batch!=nullptr,1)){
     dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_DS,ref,0,0,0,0,0,0,nat,nullptr};
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     context->OMSetDepthStencilState(nat,ref);
    }
    if(__builtin_expect(dd_on,1)){dd_cache.ds=g;dd_cache.ds_ref=ref;dd_cache.scalar_valid|=256u;}
    break;
   }
   case SE64_DD_BOP_UPLOAD_ZERO_CB:
   case SE64_DD_BOP_UPLOAD_CB:{
    /* Wave 69+74 (bfdd38+dxvk73): Unified UPLOAD_CB + O(1) UPLOAD_ZERO_CB queued directly into Se64ExecBatch! */
    if(__builtin_expect((mr&5u)!=5u,0))goto stop_batch;
    const bool is_zero=(op.kind==SE64_DD_BOP_UPLOAD_ZERO_CB);
    const uint64_t src_va=op.a2,cbytes=op.a3;
    if(__builtin_expect((!is_zero&&!src_va)||!cbytes||cbytes>SE_D3D11_GUEST_MAP_MAX_BYTES,0))goto stop_batch;
    const int resource=bfl_object(op.a1);
    if(__builtin_expect(resource<0,0))goto stop_batch;
    const Object&obj=objects[resource];
    if(__builtin_expect(obj.role!=18||!(obj.tf_flags&1)||cbytes>obj.bytes||obj.bytes>SE_D3D11_GUEST_MAP_MAX_BYTES,0))goto stop_batch;
    const unsigned char sh=obj.stale_hint;
    const bool not_mapped=(obj.map_count==0u)||
     (sh&&sh<=SE_D3D11_GUEST_MAP_WINDOWS&&maps[sh-1].resource&&maps[sh-1].stale&&maps[sh-1].resource_slot==(unsigned)resource);
    if(__builtin_expect(!not_mapped&&window_of((unsigned)resource)>=0,0))goto stop_batch;
    const uint8_t*src=nullptr;
    if(!is_zero){
     src=__builtin_expect(cbytes<=w_sz0&&(src_va-w_lo0)<=w_sz0-cbytes,1)
      ?reinterpret_cast<const uint8_t*>((uintptr_t)src_va)
      :se64_dd_span64(w,src_va,cbytes);
     if(__builtin_expect(!src,0)){if(done==0u)miss_first=1;goto stop_batch;}
    }
    const bool cb_dedup_ok=(dd_on&&!shadowopt_on&&cbytes==obj.bytes&&cbytes<=640u);
    if(__builtin_expect(cb_dedup_ok,1)){
     auto&ce=dd_cache.cb_cache[(unsigned)resource&63u];
     if(ce.gen==dd_cache.cb_gen&&ce.resource==(uint32_t)resource&&ce.bytes==(uint32_t)cbytes){
      if(is_zero){if(ce.is_zero)break;}
      else if(cbytes>=16u){
       if(dd_ld64(ce.data)==dd_ld64(src)&&dd_ld64(ce.data+cbytes-8u)==dd_ld64(src+cbytes-8u)&&
          (cbytes==16u||__builtin_memcmp(ce.data+8u,src+8u,(size_t)cbytes-16u)==0))break;
      }else if(cbytes>=8u){
       if(dd_ld64(ce.data)==dd_ld64(src)&&(cbytes==8u||__builtin_memcmp(ce.data+8u,src+8u,(size_t)cbytes-8u)==0))break;
      }else if(__builtin_memcmp(ce.data,src,(size_t)cbytes)==0){
       break;
      }
     }
    }
    if(__builtin_expect(exec_batch!=nullptr&&!shadowopt_on,1)){
     Se64DxvkCmd64&dc=dxvk_cmds[ncmd];dc.kind=SE64_DXVK_CMD_UPLOAD_CB;dc.u0=(uint32_t)cbytes;dc.p0=obj.native;dc.p1=is_zero?nullptr:src;
     ++maps_done;++unmaps_done;
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
     if(__builtin_expect(cb_dedup_ok,1)){
      auto&ce=dd_cache.cb_cache[(unsigned)resource&63u];
      ce.gen=dd_cache.cb_gen;ce.resource=(uint32_t)resource;ce.bytes=(uint32_t)cbytes;ce.is_zero=is_zero?1u:0u;
      if(is_zero)__builtin_memset(ce.data,0,(size_t)cbytes);
      else __builtin_memcpy(ce.data,src,(size_t)cbytes);
     }else{
      dd_cache.invalidate_cb((unsigned)resource);
     }
     break;
    }
    if(ncmd&&!flush_dxvk())goto done_batch;
    if(__builtin_expect(!dd_serve_upload_cb_miss64(context,obj,(unsigned)resource,src,cbytes,is_zero,cb_dedup_ok,shadowopt_on),0))
     goto stop_batch;
    ++maps_done;++unmaps_done;
    break;
   }
   case SE64_DD_BOP_SCISSOR1:{
    const int32_t l=(int32_t)(uint32_t)op.a1,t=(int32_t)(uint32_t)(op.a1>>32);
    const int32_t ri=(int32_t)(uint32_t)op.a2,bo=(int32_t)(uint32_t)(op.a2>>32);
    if(__builtin_expect(dd_on&&(dd_cache.scalar_valid&512u)&&dd_cache.sc_rect[0]==l&&dd_cache.sc_rect[1]==t&&
                        dd_cache.sc_rect[2]==ri&&dd_cache.sc_rect[3]==bo,1))break;
    if(__builtin_expect(exec_batch!=nullptr,1)){
     dxvk_cmds[ncmd]=Se64DxvkCmd64{SE64_DXVK_CMD_SCISSOR1,(uint32_t)l,(uint32_t)t,(uint32_t)ri,(uint32_t)bo,0,0,0,nullptr,nullptr};
     dxvk_end_done[ncmd]=(uint16_t)(i+1u);dxvk_end_maps[ncmd]=(uint16_t)maps_done;dxvk_end_unmaps[ncmd]=(uint16_t)unmaps_done;++ncmd;
    }else{
     D3D11_RECT r{l,t,ri,bo};
     context->RSSetScissorRects(1u,&r);
    }
    if(__builtin_expect(dd_on,1)){
     dd_cache.sc_rect[0]=l;dd_cache.sc_rect[1]=t;dd_cache.sc_rect[2]=ri;dd_cache.sc_rect[3]=bo;
     dd_cache.scalar_valid|=512u;
    }
    break;
   }
   default:
    goto stop_batch;
   }
   ++done;
   if(!ncmd){flushed_done=done;flushed_maps=maps_done;flushed_unmaps=unmaps_done;}
  }
 stop_batch:
  if(ncmd)(void)flush_dxvk();
 done_batch:
  c->r[0]=(uint64_t)done;
  w->carry[0]=(uint64_t)maps_done;
  w->carry[1]=(uint64_t)unmaps_done;
  return miss_first?SE64_DD_MISS:0;
 }

 /* Wave 51 (bfdd27): Dedicated lean DirectCall Unmap(slot 15) and outlined setter_general so
  * se_d3d11_dd_serve4_64 becomes a zero-spill shrink-wrapped tail-call dispatcher! */
 __attribute__((noinline)) int dd_serve_unmap15_direct(SeCpu*c,ID3D11DeviceContext*context){
  uint8_t mr=dd_map_ready;
  if(__builtin_expect(!(mr&0x80u),0))mr=dd_map_ready_resolve64();
  if(__builtin_expect(!(mr&1u),0))return SE64_DD_DECLINE;
  const int resource=bfl_object(c->r[2]);
  if(resource<0)return SE64_DD_DECLINE;
  const Object&obj=objects[resource];
  if(obj.role!=18)return SE64_DD_DECLINE;
  const uint32_t sub=(uint32_t)c->r[8];
  const int k=window_of((unsigned)resource);
  if(k<0||sub!=maps[k].subresource||obj.native!=maps[k].resource||(void*)context!=maps[k].context)return SE64_DD_DECLINE;
  if(__builtin_expect(shadowopt.enabled(),0))shadowopt.on_cb_unmap(maps[k].data,maps[k].bytes);
  maps[k].context->Unmap(maps[k].resource,maps[k].subresource);
  map_slot_mark_stale((unsigned)k);
  c->r[0]=0;
  return SE64_DD_OK_UNMAP;
 }

 __attribute__((noinline)) int dd_serve_setter_general(SeCpu*c,ID3D11DeviceContext*context,unsigned slot,SeDdWin64*w,const uint8_t*ret){
  const bool buffers=slot==7||slot==16||slot==22||slot==62||slot==66||slot==71,views=slot==8||slot==25||slot==31||slot==59||slot==63||slot==67;
  const uint32_t start=(uint32_t)c->r[2],count=(uint32_t)c->r[8];const uint64_t array=c->r[9];
  const uint32_t limit=buffers?D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT:views?D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT:D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
  if(start>=limit||count>limit-start||(count&&!array))return SE64_DD_DECLINE;
  if(!count){
   switch(slot){
   case 7:context->VSSetConstantBuffers(start,0,nullptr);break;case 16:context->PSSetConstantBuffers(start,0,nullptr);break;case 22:context->GSSetConstantBuffers(start,0,nullptr);break;
   case 62:context->HSSetConstantBuffers(start,0,nullptr);break;case 66:context->DSSetConstantBuffers(start,0,nullptr);break;case 71:context->CSSetConstantBuffers(start,0,nullptr);break;
   case 8:context->PSSetShaderResources(start,0,nullptr);break;case 25:context->VSSetShaderResources(start,0,nullptr);break;case 31:context->GSSetShaderResources(start,0,nullptr);break;
   case 59:context->HSSetShaderResources(start,0,nullptr);break;case 63:context->DSSetShaderResources(start,0,nullptr);break;case 67:context->CSSetShaderResources(start,0,nullptr);break;
   case 10:context->PSSetSamplers(start,0,nullptr);break;case 26:context->VSSetSamplers(start,0,nullptr);break;case 32:context->GSSetSamplers(start,0,nullptr);break;
   case 61:context->HSSetSamplers(start,0,nullptr);break;case 65:context->DSSetSamplers(start,0,nullptr);break;default:context->CSSetSamplers(start,0,nullptr);break;}
   return dd_finish_opt(c,ret);
  }
  if(count>bfl_max_array64)return SE64_DD_DECLINE;
  const uint8_t*entries=se64_dd_span64(w,array,(uint64_t)count*8);if(!entries)return SE64_DD_MISS;
  const bool tileopt_srv=views&&tileopt.enabled()&&slot!=67;
  if(__builtin_expect(count==1u,1)){
   void*nat=nullptr;ID3D11Resource*sres=nullptr;
   const uint64_t g=dd_ld64(entries);
   if(__builtin_expect(dd_dedup_on,1)){
    if(slot==7&&(dd_cache.vs_cb_valid&(1u<<start))&&dd_cache.vs_cb[start]==g)return dd_finish_opt(c,ret);
    if(slot==16&&(dd_cache.ps_cb_valid&(1u<<start))&&dd_cache.ps_cb[start]==g)return dd_finish_opt(c,ret);
    if(slot==10&&(dd_cache.ps_smp_valid&(1u<<start))&&dd_cache.ps_smp[start]==g)return dd_finish_opt(c,ret);
    if(slot==26&&(dd_cache.vs_smp_valid&(1u<<start))&&dd_cache.vs_smp[start]==g)return dd_finish_opt(c,ret);
   }
   if(g){
    const int index=bfl_object(g);if(index<0)return SE64_DD_DECLINE;const Object&obj=objects[index];const unsigned r=obj.role;
    if(buffers?!((index>=4&&index<8)||r==18):views?r!=11:r!=14)return SE64_DD_DECLINE;
    nat=obj.native;
    if(__builtin_expect(tileopt_srv,0))sres=static_cast<ID3D11Resource*>(obj.parent);
   }
   auto*b=reinterpret_cast<ID3D11Buffer*const*>(&nat);auto*v=reinterpret_cast<ID3D11ShaderResourceView*const*>(&nat);auto*m=reinterpret_cast<ID3D11SamplerState*const*>(&nat);
   if(__builtin_expect(tileopt_srv,0))tileopt.on_set_gfx_srvs(context,se64_fastdisp::srv_slot_to_stage(slot),start,1u,v,&sres);
   switch(slot){
   case 7:context->VSSetConstantBuffers(start,1u,b);if(__builtin_expect(dd_dedup_on,1)){dd_cache.vs_cb[start]=g;dd_cache.vs_cb_valid|=(1u<<start);}break;
   case 16:context->PSSetConstantBuffers(start,1u,b);if(__builtin_expect(dd_dedup_on,1)){dd_cache.ps_cb[start]=g;dd_cache.ps_cb_valid|=(1u<<start);}break;
   case 22:context->GSSetConstantBuffers(start,1u,b);break;
   case 62:context->HSSetConstantBuffers(start,1u,b);break;case 66:context->DSSetConstantBuffers(start,1u,b);break;case 71:context->CSSetConstantBuffers(start,1u,b);break;
   case 8:context->PSSetShaderResources(start,1u,v);break;case 25:context->VSSetShaderResources(start,1u,v);break;case 31:context->GSSetShaderResources(start,1u,v);break;
   case 59:context->HSSetShaderResources(start,1u,v);break;case 63:context->DSSetShaderResources(start,1u,v);break;case 67:context->CSSetShaderResources(start,1u,v);break;
   case 10:context->PSSetSamplers(start,1u,m);if(__builtin_expect(dd_dedup_on,1)){dd_cache.ps_smp[start]=g;dd_cache.ps_smp_valid|=(1u<<start);}break;
   case 26:context->VSSetSamplers(start,1u,m);if(__builtin_expect(dd_dedup_on,1)){dd_cache.vs_smp[start]=g;dd_cache.vs_smp_valid|=(1u<<start);}break;
   case 32:context->GSSetSamplers(start,1u,m);break;
   case 61:context->HSSetSamplers(start,1u,m);break;case 65:context->DSSetSamplers(start,1u,m);break;default:context->CSSetSamplers(start,1u,m);break;}
   return dd_finish_opt(c,ret);
  }
  return dd_serve_setters_multi(c,context,slot,ret,start,count,entries,buffers,views,tileopt_srv);
 }

 template<bool DirectCall=false>
 __attribute__((noinline)) int dd_serve_slot_rest(SeCpu*c,ID3D11DeviceContext*context,unsigned slot,SeDdWin64*w,const uint8_t*ret){
  switch(slot){
  case 15:{ /* cls-3 Unmap (non-DirectCall path) */
   uint8_t mr=dd_map_ready;
   if(__builtin_expect(!(mr&0x80u),0))mr=dd_map_ready_resolve64();
   if(__builtin_expect(!(mr&1u),0))return SE64_DD_DECLINE;
   const int resource=bfl_object(c->r[2]);
   if(resource<0)return SE64_DD_DECLINE;
   const Object&obj=objects[resource];
   if(obj.role!=18)return SE64_DD_DECLINE;
   const uint32_t sub=(uint32_t)c->r[8];
   const int k=window_of((unsigned)resource);
   if(k<0||sub!=maps[k].subresource||obj.native!=maps[k].resource||(void*)context!=maps[k].context)return SE64_DD_DECLINE;
   if(__builtin_expect(shadowopt.enabled(),0))shadowopt.on_cb_unmap(maps[k].data,maps[k].bytes);
   maps[k].context->Unmap(maps[k].resource,maps[k].subresource);
   map_slot_mark_stale((unsigned)k);
   dd_finish_t<DirectCall>(c,ret);
   return SE64_DD_OK_UNMAP;
  }
  case 14:
   return dd_serve_map14<DirectCall>(c,context,w,ret);
  case 7:{ /* Wave 47: dedicated VSSetConstantBuffers count==1 fast lane */
   const uint32_t start=(uint32_t)c->r[2],count=(uint32_t)c->r[8];const uint64_t array=c->r[9];
   if(__builtin_expect(count==1u&&start<D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT&&array!=0u,1)){
    const uint8_t*entries=se64_dd_span64(w,array,8);if(__builtin_expect(!entries,0))return SE64_DD_MISS;
    const uint64_t g=dd_ld64(entries);
    if(__builtin_expect(dd_dedup_on&&(dd_cache.vs_cb_valid&(1u<<start))&&dd_cache.vs_cb[start]==g,1))return dd_finish_t<DirectCall>(c,ret);
    ID3D11Buffer*nat=nullptr;
    if(g){const int index=bfl_object(g);if(__builtin_expect(index<0,0))return SE64_DD_DECLINE;const Object&obj=objects[index];if(__builtin_expect(!((index>=4&&index<8)||obj.role==18),0))return SE64_DD_DECLINE;nat=static_cast<ID3D11Buffer*>(obj.native);}
    context->VSSetConstantBuffers(start,1u,&nat);
    if(__builtin_expect(dd_dedup_on,1)){dd_cache.vs_cb[start]=g;dd_cache.vs_cb_valid|=(1u<<start);}
    return dd_finish_t<DirectCall>(c,ret);
   }
   return dd_serve_setter_general(c,context,slot,w,DirectCall?nullptr:ret);
  }
  case 16:{ /* Wave 47: dedicated PSSetConstantBuffers count==1 fast lane */
   const uint32_t start=(uint32_t)c->r[2],count=(uint32_t)c->r[8];const uint64_t array=c->r[9];
   if(__builtin_expect(count==1u&&start<D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT&&array!=0u,1)){
    const uint8_t*entries=se64_dd_span64(w,array,8);if(__builtin_expect(!entries,0))return SE64_DD_MISS;
    const uint64_t g=dd_ld64(entries);
    if(__builtin_expect(dd_dedup_on&&(dd_cache.ps_cb_valid&(1u<<start))&&dd_cache.ps_cb[start]==g,1))return dd_finish_t<DirectCall>(c,ret);
    ID3D11Buffer*nat=nullptr;
    if(g){const int index=bfl_object(g);if(__builtin_expect(index<0,0))return SE64_DD_DECLINE;const Object&obj=objects[index];if(__builtin_expect(!((index>=4&&index<8)||obj.role==18),0))return SE64_DD_DECLINE;nat=static_cast<ID3D11Buffer*>(obj.native);}
    context->PSSetConstantBuffers(start,1u,&nat);
    if(__builtin_expect(dd_dedup_on,1)){dd_cache.ps_cb[start]=g;dd_cache.ps_cb_valid|=(1u<<start);}
    return dd_finish_t<DirectCall>(c,ret);
   }
   return dd_serve_setter_general(c,context,slot,w,DirectCall?nullptr:ret);
  }
  case 8:{ /* Wave 47+49: dedicated PSSetShaderResources count==1 fast lane + safe ps_srv[0..15] dedup */
   const uint32_t start=(uint32_t)c->r[2],count=(uint32_t)c->r[8];const uint64_t array=c->r[9];
   if(__builtin_expect(count==1u&&start<D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT&&array!=0u,1)){
    const uint8_t*entries=se64_dd_span64(w,array,8);if(__builtin_expect(!entries,0))return SE64_DD_MISS;
    const uint64_t g=dd_ld64(entries);
    if(__builtin_expect(dd_dedup_on&&start<16u&&(dd_cache.ps_srv_valid&(1u<<start))&&dd_cache.ps_srv[start]==g,1))return dd_finish_t<DirectCall>(c,ret);
    ID3D11ShaderResourceView*nat=nullptr;ID3D11Resource*sres=nullptr;
    const bool to=tileopt.enabled();
    if(g){const int index=bfl_object(g);if(__builtin_expect(index<0,0))return SE64_DD_DECLINE;const Object&obj=objects[index];if(__builtin_expect(obj.role!=11,0))return SE64_DD_DECLINE;nat=static_cast<ID3D11ShaderResourceView*>(obj.native);if(__builtin_expect(to,0))sres=static_cast<ID3D11Resource*>(obj.parent);}
    const bool was_def=to&&tileopt.is_deferred();
    if(__builtin_expect(to,0)){
     if(__builtin_expect(start<16u,1))tileopt.on_set_ps_srvs_fast(context,start,1u,&nat,&sres);
     else tileopt.on_set_gfx_srvs(context,se64_fastdisp::srv_slot_to_stage(8),start,1u,&nat,&sres);
    }
    context->PSSetShaderResources(start,1u,&nat);
    if(__builtin_expect(was_def&&!tileopt.is_deferred(),0)){dd_cache.ps_srv_valid=0;}
    else if(__builtin_expect(dd_dedup_on&&start<16u,1)){dd_cache.ps_srv[start]=g;dd_cache.ps_srv_valid|=(1u<<start);}
    return dd_finish_t<DirectCall>(c,ret);
   }
   return dd_serve_setter_general(c,context,slot,w,DirectCall?nullptr:ret);
  }
  case 10:{ /* Wave 47: dedicated PSSetSamplers count==1 fast lane */
   const uint32_t start=(uint32_t)c->r[2],count=(uint32_t)c->r[8];const uint64_t array=c->r[9];
   if(__builtin_expect(count==1u&&start<D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT&&array!=0u,1)){
    const uint8_t*entries=se64_dd_span64(w,array,8);if(__builtin_expect(!entries,0))return SE64_DD_MISS;
    const uint64_t g=dd_ld64(entries);
    if(__builtin_expect(dd_dedup_on&&(dd_cache.ps_smp_valid&(1u<<start))&&dd_cache.ps_smp[start]==g,1))return dd_finish_t<DirectCall>(c,ret);
    ID3D11SamplerState*nat=nullptr;
    if(g){const int index=bfl_object(g);if(__builtin_expect(index<0,0))return SE64_DD_DECLINE;const Object&obj=objects[index];if(__builtin_expect(obj.role!=14,0))return SE64_DD_DECLINE;nat=static_cast<ID3D11SamplerState*>(obj.native);}
    context->PSSetSamplers(start,1u,&nat);
    if(__builtin_expect(dd_dedup_on,1)){dd_cache.ps_smp[start]=g;dd_cache.ps_smp_valid|=(1u<<start);}
    return dd_finish_t<DirectCall>(c,ret);
   }
   return dd_serve_setter_general(c,context,slot,w,DirectCall?nullptr:ret);
  }
  case 22:case 62:case 66:case 71:case 25:case 31:case 59:case 63:case 67:case 26:case 32:case 61:case 65:case 70:
   return dd_serve_setter_general(c,context,slot,w,DirectCall?nullptr:ret);
  case 9:case 11:case 69:case 23:case 60:case 64:{ /* lean_shaders */
   const uint64_t shader=c->r[2],instances=c->r[8];const uint32_t instance_count=(uint32_t)c->r[9];
   if(instances||instance_count)return SE64_DD_DECLINE;
   if(__builtin_expect(dd_dedup_on,1)){
    if(slot==11&&(dd_cache.scalar_valid&1u)&&dd_cache.vs_sh==shader)return dd_finish_t<DirectCall>(c,ret);
    if(slot==9&&(dd_cache.scalar_valid&2u)&&dd_cache.ps_sh==shader)return dd_finish_t<DirectCall>(c,ret);
   }
   const unsigned want=slot==11?21u:slot==9?22u:slot==69?23u:slot==23?27u:slot==60?28u:29u;
   void*native=nullptr;
   if(shader){const int index=bfl_object(shader);if(index<0)return SE64_DD_DECLINE;const Object&obj=objects[index];if(obj.role!=want)return SE64_DD_DECLINE;native=obj.native;}
   switch(slot){
   case 11:context->VSSetShader(static_cast<ID3D11VertexShader*>(native),nullptr,0);if(__builtin_expect(dd_dedup_on,1)){dd_cache.vs_sh=shader;dd_cache.scalar_valid|=1u;}break;
   case 9:context->PSSetShader(static_cast<ID3D11PixelShader*>(native),nullptr,0);if(__builtin_expect(dd_dedup_on,1)){dd_cache.ps_sh=shader;dd_cache.scalar_valid|=2u;}break;
   case 69:context->CSSetShader(static_cast<ID3D11ComputeShader*>(native),nullptr,0);break;case 23:context->GSSetShader(static_cast<ID3D11GeometryShader*>(native),nullptr,0);break;case 60:context->HSSetShader(static_cast<ID3D11HullShader*>(native),nullptr,0);break;default:context->DSSetShader(static_cast<ID3D11DomainShader*>(native),nullptr,0);break;}
   return dd_finish_t<DirectCall>(c,ret);
  }
  case 17:case 43:{ /* lean_ia17 */
   const uint64_t guest=c->r[2];
   if(__builtin_expect(dd_dedup_on,1)){
    if(slot==17&&(dd_cache.scalar_valid&4u)&&dd_cache.il==guest)return dd_finish_t<DirectCall>(c,ret);
    if(slot==43&&(dd_cache.scalar_valid&8u)&&dd_cache.rs==guest)return dd_finish_t<DirectCall>(c,ret);
   }
   void*native=nullptr;
   if(guest){const int index=bfl_object(guest);if(index<0)return SE64_DD_DECLINE;const Object&obj=objects[index];if(obj.role!=(slot==17?26u:17u))return SE64_DD_DECLINE;native=obj.native;}
   if(slot==17){context->IASetInputLayout(static_cast<ID3D11InputLayout*>(native));if(__builtin_expect(dd_dedup_on,1)){dd_cache.il=guest;dd_cache.scalar_valid|=4u;}}
   else{context->RSSetState(static_cast<ID3D11RasterizerState*>(native));if(__builtin_expect(dd_dedup_on,1)){dd_cache.rs=guest;dd_cache.scalar_valid|=8u;}}
   return dd_finish_t<DirectCall>(c,ret);
  }
  case 24:{ /* lean_ia24 */
   const uint32_t topology=(uint32_t)c->r[2];
   if(!topology||topology>D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ)return SE64_DD_DECLINE;
   if(__builtin_expect(dd_dedup_on&&(dd_cache.scalar_valid&16u)&&dd_cache.topo==topology,1))return dd_finish_t<DirectCall>(c,ret);
   context->IASetPrimitiveTopology((D3D11_PRIMITIVE_TOPOLOGY)topology);
   if(__builtin_expect(dd_dedup_on,1)){dd_cache.topo=topology;dd_cache.scalar_valid|=16u;}
   return dd_finish_t<DirectCall>(c,ret);
  }
  case 18:{ /* lean_ia18 */
   const uint8_t*sa=se64_dd_span64(w,c->r[4]+(DirectCall?32u:40u),16);if(!sa)return SE64_DD_MISS; /* se_winarg 4,5 */
   const uint32_t start=(uint32_t)c->r[2],count=(uint32_t)c->r[8];const uint64_t array=c->r[9],strides=dd_ld64(sa),offsets=dd_ld64(sa+8);
   if(start>=D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT||count>D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT-start||(count&&(!array||!strides||!offsets)))return SE64_DD_DECLINE;
   if(!count){context->IASetVertexBuffers(start,0,nullptr,nullptr,nullptr);return dd_finish_t<DirectCall>(c,ret);}
   if(__builtin_expect(count==1u,1)){
    unsigned hint=0u;
    const uint8_t*e=se64_dd_span_hint64(w,array,8,&hint);if(!e)return SE64_DD_MISS;
    const uint8_t*se=se64_dd_span_hint64(w,strides,4,&hint);if(!se)return SE64_DD_MISS;
    const uint8_t*of=se64_dd_span_hint64(w,offsets,4,&hint);if(!of)return SE64_DD_MISS;
    UINT s0,f0;__builtin_memcpy(&s0,se,4);__builtin_memcpy(&f0,of,4);
    const uint64_t g=dd_ld64(e);
    if(__builtin_expect(dd_dedup_on&&start==0u&&(dd_cache.scalar_valid&64u)&&dd_cache.vb0==g&&dd_cache.vb0_stride==s0&&dd_cache.vb0_off==f0,0))
     return dd_finish_t<DirectCall>(c,ret);
    ID3D11Buffer*nat=nullptr;
    if(g){const int index=bfl_object(g);if(index<0)return SE64_DD_DECLINE;const Object&obj=objects[index];if(!((index>=4&&index<8)||obj.role==18))return SE64_DD_DECLINE;nat=static_cast<ID3D11Buffer*>(obj.native);}
    context->IASetVertexBuffers(start,1u,&nat,&s0,&f0);
    if(__builtin_expect(dd_dedup_on&&start==0u,1)){dd_cache.vb0=g;dd_cache.vb0_stride=s0;dd_cache.vb0_off=f0;dd_cache.scalar_valid|=64u;}
    return dd_finish_t<DirectCall>(c,ret);
   }
   return dd_serve_ia18_multi(c,context,w,DirectCall?nullptr:ret,start,count,array,strides,offsets);
  }
  case 19:{ /* lean_ia19 */
   const uint64_t guest=c->r[2];const uint32_t format=(uint32_t)c->r[8],offset=(uint32_t)c->r[9];
   if(__builtin_expect(dd_dedup_on&&(dd_cache.scalar_valid&32u)&&dd_cache.ib==guest&&dd_cache.ib_fmt==format&&dd_cache.ib_off==offset,0))
    return dd_finish_t<DirectCall>(c,ret);
   ID3D11Buffer*native=nullptr;
   if(guest){const int index=bfl_object(guest);if(index<0)return SE64_DD_DECLINE;const Object&obj=objects[index];if(!((index>=4&&index<8)||obj.role==18))return SE64_DD_DECLINE;native=static_cast<ID3D11Buffer*>(obj.native);
    if(format!=DXGI_FORMAT_R16_UINT&&format!=DXGI_FORMAT_R32_UINT)return SE64_DD_DECLINE;}
   context->IASetIndexBuffer(native,(DXGI_FORMAT)format,offset);
   if(__builtin_expect(dd_dedup_on,1)){dd_cache.ib=guest;dd_cache.ib_fmt=format;dd_cache.ib_off=offset;dd_cache.scalar_valid|=32u;}
   return dd_finish_t<DirectCall>(c,ret);
  }
  case 12:case 13:{ /* lean_draw12 VERBATIM */
   const uint32_t count=(uint32_t)c->r[2],start=(uint32_t)c->r[8];const int32_t base_vertex=slot==12?(int32_t)(uint32_t)c->r[9]:0;
   if(count>UINT32_C(0x1000000))return SE64_DD_DECLINE;
   if(__builtin_expect(shadowopt.should_skip_draw(),0))return dd_finish_t<DirectCall>(c,ret);
   ++draws;
   if(__builtin_expect(ge1p_mode>=0&&(ge1p_mode==0||(vp_narrow_known&&!vp_narrow))&&!draw_diag_needed(),1)){
    tileopt.before_draw(context,false);
    if(__builtin_expect(gputime.recording(),0))gputime.on_draw(context,count,1);
    if(slot==13)context->Draw(count,start);else context->DrawIndexed(count,start,base_vertex);
    return dd_finish_t<DirectCall>(c,ret);
   }
   return dd_serve_draw12_slow(c,context,slot,DirectCall?nullptr:ret,count,start,base_vertex);
  }
  case 20:case 21:
   return dd_serve_draw20(c,context,slot,w,DirectCall?nullptr:ret);
  case SE64_DD_SLOT_BATCH64:
   if constexpr(DirectCall)return dd_serve_batch64(c,context,w);
   return SE64_DD_DECLINE;
  default:
   return dd_serve_rare(c,context,slot,w,DirectCall?nullptr:ret);
  }
 }

 inline __attribute__((always_inline)) ID3D11DeviceContext* dd_validate_ctx(SeCpu*c){
  if(__builtin_expect(!dd_cfg_ok,0)){
   if(lean_state<0)(void)lean_now_repoll64();
   if(!dd_cfg_ok)return nullptr;
  }
  const Object&ctx_obj=objects[1];
  void*const raw_ctx=ctx_obj.native;
  if(__builtin_expect(c->error!=0||c->r[1]!=dd_ctx_guest||ctx_obj.role!=1u||!ctx_obj.references||!raw_ctx||c->platform_context!=nullptr,0))return nullptr;
#ifdef SE64_BRIDGE_PTR64_H
  if(__builtin_expect(__atomic_load_n(&se_bridge_cpumain_off64,__ATOMIC_RELAXED)!=0,0))return nullptr;
#endif
  if(__builtin_expect(frame_capture.active(),0))return nullptr;
  return static_cast<ID3D11DeviceContext*>(raw_ctx);
 }

 inline __attribute__((always_inline)) int dd_serve_batch_direct(SeCpu*c,SeDdWin64*w){
  ID3D11DeviceContext*context=dd_validate_ctx(c);
  if(__builtin_expect(!context,0))return SE64_DD_DECLINE;
  return dd_serve_batch64(c,context,w);
 }

 inline __attribute__((always_inline)) int dd_serve_direct4(SeCpu*c,unsigned slot,SeDdWin64*w){
  ID3D11DeviceContext*context=dd_validate_ctx(c);
  if(__builtin_expect(!context,0))return SE64_DD_DECLINE;
  if(slot==14u)return dd_serve_map14<true>(c,context,w,nullptr);
  if(slot==15u)return dd_serve_unmap15_direct(c,context);
  if(slot==SE64_DD_SLOT_BATCH64)return dd_serve_batch64(c,context,w);
  return dd_serve_slot_rest<true>(c,context,slot,w,nullptr);
 }

 template<bool DirectCall=false>
 inline __attribute__((always_inline)) int dd_serve_slot(SeCpu*c,unsigned slot,SeDdWin64*w){
  if constexpr(DirectCall)return dd_serve_direct4(c,slot,w);
  ID3D11DeviceContext*context=dd_validate_ctx(c);
  if(__builtin_expect(!context,0))return SE64_DD_DECLINE;
  const uint8_t*const ret=se64_dd_span64(w,c->r[4],8);
  if(__builtin_expect(!ret,0))return SE64_DD_MISS; /* = dispatch_body's ret-slot se_ptr */
  return dd_serve_slot_rest<false>(c,context,slot,w,ret);
 }
 __attribute__((noinline)) int dd_serve(SeCpu*c,uint64_t target,SeDdWin64*w){
  const uint64_t off=target-thunks;
  if(__builtin_expect(off-UINT64_C(0x1000)>=UINT64_C(0x1000)||(off&15u),0))return SE64_DD_DECLINE; /* primary bank kind 1 only */
  const unsigned slot=(unsigned)(off>>4)&255u;
  if(!dd_slot64(slot))return SE64_DD_DECLINE;
  return dd_serve_slot<false>(c,slot,w);
 }
