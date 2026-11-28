 /* R21 se64-bridgefast (bf): LEAN FAST LANE for the hottest immediate-context state setters.
  * Included INSIDE class SeD3D11GuestBridge (public section, before dispatch()).
  *
  * Problem (Odin 3 main profile nt88t5): every turn-free cls-1 bridge call runs dispatch_body, a
  * 95 KiB function with a 20 KiB stack frame: prologue (11 callee-saved spills + 0x5180 frame), the
  * thunk decode, the kind/role/slots table walk, the frame-capture slot list, the slot-2 over-release
  * test, the fastobj arg-0 test, the ret-slot se_ptr, lean_now and the 30-way lean jump switch
  * (~190 instructions) before the lean block of the method even starts; object() is an out-of-line
  * call per bound object (~40 with the call frame).
  *
  * Lane: se_d3d11_guest_dispatch_scoped64 (inside the libcdiet gate scope, under the driver's
  * bridge_lock - exactly where dispatch() ran) calls bfl_serve() first when the switch is on. It
  * covers 29 context slots: the lean_setters group (VS/PS/GS/HS/DS/CS Set{ConstantBuffers,
  * ShaderResources,Samplers}), the lean_shaders group (VS/PS/GS/HS/DS/CS SetShader), IASetInputLayout,
  * RSSetState, IASetPrimitiveTopology, IASetVertexBuffers, IASetIndexBuffer.
  *
  * Exactness law: for a covered slot dispatch_body's path to the lean block is a sequence of tests
  * that are all decided before the first side effect: kind 1 is the context (role 1, slots(1)=115
  * > every covered slot), frame capture inactive (the capture note list contains every covered
  * slot), not slot 2, fastobj && !cpumain_off -> the arg-0 test, then ret_ptr=se_ptr(rsp,8), then
  * lean_now() -> goto the lean block. bfl_serve re-tests exactly those conditions and DECLINES
  * (returns SE64_BFL_DECLINE, the caller runs the unchanged dispatch()) whenever one differs from
  * the served shape - BEFORE any guest-visible effect. Additionally declined: the d3d11prof census
  * (it wraps dispatch_body), fastdisp (memo path), an armed shadow observer/trace (platform_context:
  * se_ptr's observed slow path), tileopt SRV tracking (views), counts above the lane's array size.
  * After the decision the lane runs the lean block's code VERBATIM (same se_winarg/se_ptr/object
  * calls in the same order, same stop() outcomes, same native call, same finish_fast), so every
  * guest-visible result (registers, rip/rsp, c->error, memory accesses) is the lean block's. The
  * only differences are internal: a decline after the ret-slot lookup + lean_now re-runs both in
  * dispatch_body (se_ptr hint already warm: same region; lean poll counter advances twice for that
  * call = the 2^18 switch re-poll cadence only).
  * object(): bfl_object() is the fastobj branch of object() inlined (pure: same decode, same
  * references/native test). */
#define SE64_BFL_DECLINE (-2147483647-1)
 /* slots {7,16,22,62,8,25,31,59,63,10,26,32,61,9,11,23,60,17,43,24,18,19} and {66,71,67,65,70,69,64} (check_bfl64 recomputes) */
 static constexpr uint64_t bfl_mask_lo64=UINT64_C(0xf800080187cf0f80);
 static constexpr uint64_t bfl_mask_hi64=UINT64_C(0xef);
 static inline __attribute__((always_inline)) bool bfl_slot64(unsigned s){return s<64?((bfl_mask_lo64>>s)&1u):s<128?((bfl_mask_hi64>>(s-64))&1u):false;}
 static constexpr unsigned bfl_max_array64=16; /* covers every count Skyrim binds per call; larger -> decline */
 /* object() with fastobj==true, inlined (Wave 10: 2-way bank split + shift/mask, zero div/mod; bit-identical decode) */
 inline __attribute__((always_inline)) int bfl_object(uint64_t p)const{
  if(__builtin_expect(p<base,0))return -1;
  const uint64_t offset=p-base;
  if(__builtin_expect((offset&15u)!=0u,0))return -1;
  uint64_t index;
  if(offset>=UINT64_C(0x2000000)){
   if(offset>=SE_D3D11_GUEST_COMPACT_PROXY_OFFSET){
    const uint64_t d=offset-SE_D3D11_GUEST_COMPACT_PROXY_OFFSET;
    if(__builtin_expect(d>=(kinds-SE_D3D11_GUEST_COMPACT_START)*UINT64_C(16),0))return -1;
    index=SE_D3D11_GUEST_COMPACT_START+(d>>4);
   }else{
    const uint64_t bank=offset>>25;
    const uint64_t local=offset&UINT64_C(0x1ffffff);
    if(__builtin_expect(bank>3u||local-UINT64_C(0x1000000)>=UINT64_C(0x10000),0))return -1;
    index=(bank<<12)+((local-UINT64_C(0x1000000))>>4);
   }
  }else{
   if(offset-UINT64_C(0x1008000)<UINT64_C(0xc000))index=1024u+((offset-UINT64_C(0x1008000))>>4);
   else if(offset-UINT64_C(0x8000)<UINT64_C(0x1000))index=(offset-UINT64_C(0x8000))>>4;
   else if(offset-UINT64_C(0x408000)<UINT64_C(0x2000))index=512u+((offset-UINT64_C(0x408000))>>4);
   else if(offset-UINT64_C(0x208000)<UINT64_C(0x1000))index=256u+((offset-UINT64_C(0x208000))>>4);
   else return -1;
  }
  if(__builtin_expect(index>=kinds,0))return -1;
  const auto&ob=objects[index];
  if(__builtin_expect(!ob.references||!ob.native,0))return -1;
  return (int)index;
 }
 /* = se_ptr(c,addr,n,0) INSIDE the gate scope this call entered (held==c->region_gate, cpumain on, no
  * platform_context, n>0, thread shadow compiled out): se_ptr's inline fast path tests tls->hint first and
  * returns that region's pointer; the lane does the same test with the descriptor count/array it loaded once
  * (stable: registry writers are excluded while the scope is held) and runs the real se_ptr on a miss. */
 static inline __attribute__((always_inline)) uint8_t*bfl_ptr(SeCpu*c,const struct SeBridgeTls64*tls,const SeRegion*regions,size_t count,uint64_t addr,size_t n){
  const size_t h=tls->hint;
  if(__builtin_expect(h<count&&se_bridge_region_has64(&regions[h],addr,n,0),1))return regions[h].data+(addr-regions[h].base);
  return se_ptr(c,addr,n,0);
 }
 __attribute__((noinline)) int bfl_serve(SeCpu*c,uint64_t target){
  const uint64_t off=target-thunks;
  if(__builtin_expect(off-UINT64_C(0x1000)>=UINT64_C(0x1000)||(off&15u),0))return SE64_BFL_DECLINE; /* primary bank kind 1 only */
  const unsigned slot=(unsigned)(off>>4)&255u;
  if(!bfl_slot64(slot))return SE64_BFL_DECLINE;
  /* dispatch_body's pre-lean tests for kind 1 (see the law above) + the lane's own exclusions */
  if(__builtin_expect(prof.armed||!fastobj||fastdisp||cpumain_off()||objects[1].role!=1u||frame_capture.active()||c->platform_context!=nullptr,0))return SE64_BFL_DECLINE;
  if(__builtin_expect(c->r[1]!=base+0x8010||!objects[1].references||!objects[1].native,0))return SE64_BFL_DECLINE;
  const struct SeBridgeTls64*const tls=se_bridge_tls_ptr64();
  const size_t rcount=c->region_count_shared?*c->region_count_shared:c->region_count;const SeRegion*const regions=c->regions;
  Object&o=objects[1];uint8_t*const ret_ptr=bfl_ptr(c,tls,regions,rcount,c->r[4],8);if(!ret_ptr)return c->error; /* = dispatch_body's se_ptr */
  if(__builtin_expect(!lean_now(),0))return SE64_BFL_DECLINE;
  auto*context=static_cast<ID3D11DeviceContext*>(o.native);
  switch(slot){
  case 7:case 16:case 22:case 62:case 66:case 71:case 8:case 25:case 31:case 59:case 63:case 67:case 10:case 26:case 32:case 61:case 65:case 70:{
   /* lean_setters (fastdisp=false, tileopt_srv=false -> need_idx=false) */
   const bool buffers=slot==7||slot==16||slot==22||slot==62||slot==66||slot==71,views=slot==8||slot==25||slot==31||slot==59||slot==63||slot==67;
   if(views&&tileopt.enabled()&&slot!=67)return SE64_BFL_DECLINE;
   uint32_t start=(uint32_t)se_winarg(c,1),count=(uint32_t)se_winarg(c,2);uint64_t array=se_winarg(c,3);if(c->error)return c->error;
   const uint32_t limit=buffers?D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT:views?D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT:D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
   if(start>=limit||count>limit-start||(count&&!array))return stop(c);
   if(!count){
    switch(slot){
    case 7:context->VSSetConstantBuffers(start,0,nullptr);break;case 16:context->PSSetConstantBuffers(start,0,nullptr);break;case 22:context->GSSetConstantBuffers(start,0,nullptr);break;
    case 62:context->HSSetConstantBuffers(start,0,nullptr);break;case 66:context->DSSetConstantBuffers(start,0,nullptr);break;case 71:context->CSSetConstantBuffers(start,0,nullptr);break;
    case 8:context->PSSetShaderResources(start,0,nullptr);break;case 25:context->VSSetShaderResources(start,0,nullptr);break;case 31:context->GSSetShaderResources(start,0,nullptr);break;
    case 59:context->HSSetShaderResources(start,0,nullptr);break;case 63:context->DSSetShaderResources(start,0,nullptr);break;case 67:context->CSSetShaderResources(start,0,nullptr);break;
    case 10:context->PSSetSamplers(start,0,nullptr);break;case 26:context->VSSetSamplers(start,0,nullptr);break;case 32:context->GSSetSamplers(start,0,nullptr);break;
    case 61:context->HSSetSamplers(start,0,nullptr);break;case 65:context->DSSetSamplers(start,0,nullptr);break;default:context->CSSetSamplers(start,0,nullptr);break;}
    return finish_fast(c,0,ret_ptr);
   }
   if(count>bfl_max_array64)return SE64_BFL_DECLINE; /* nothing guest-visible done since the ret-slot lookup */
   void*natives[bfl_max_array64];uint64_t guests[bfl_max_array64];
   const uint8_t*entries=bfl_ptr(c,tls,regions,rcount,array,(size_t)count*8);if(!entries)return c->error;
   if(count==1)__builtin_memcpy(&guests[0],entries,8);else for(uint32_t i=0;i<count;++i)__builtin_memcpy(&guests[i],entries+(size_t)i*8,8); /* = memcpy(guests,entries,count*8) */
   for(uint32_t i=0;i<count;++i){const uint64_t g=guests[i];if(!g){natives[i]=nullptr;continue;}
    int index=bfl_object(g);if(index<0)return stop(c);unsigned r=objects[index].role;
    if(buffers?!((index>=4&&index<8)||r==18):views?r!=11:r!=14)return stop(c);natives[i]=objects[index].native;}
   auto*b=reinterpret_cast<ID3D11Buffer*const*>(natives);auto*v=reinterpret_cast<ID3D11ShaderResourceView*const*>(natives);auto*m=reinterpret_cast<ID3D11SamplerState*const*>(natives);
   switch(slot){
   case 7:context->VSSetConstantBuffers(start,count,b);break;case 16:context->PSSetConstantBuffers(start,count,b);break;case 22:context->GSSetConstantBuffers(start,count,b);break;
   case 62:context->HSSetConstantBuffers(start,count,b);break;case 66:context->DSSetConstantBuffers(start,count,b);break;case 71:context->CSSetConstantBuffers(start,count,b);break;
   case 8:context->PSSetShaderResources(start,count,v);break;case 25:context->VSSetShaderResources(start,count,v);break;case 31:context->GSSetShaderResources(start,count,v);break;
   case 59:context->HSSetShaderResources(start,count,v);break;case 63:context->DSSetShaderResources(start,count,v);break;case 67:context->CSSetShaderResources(start,count,v);break;
   case 10:context->PSSetSamplers(start,count,m);break;case 26:context->VSSetSamplers(start,count,m);break;case 32:context->GSSetSamplers(start,count,m);break;
   case 61:context->HSSetSamplers(start,count,m);break;case 65:context->DSSetSamplers(start,count,m);break;default:context->CSSetSamplers(start,count,m);break;}
   return finish_fast(c,0,ret_ptr);
  }
  case 9:case 11:case 69:case 23:case 60:case 64:{ /* lean_shaders */
   uint64_t shader=se_winarg(c,1),instances=se_winarg(c,2);uint32_t instance_count=(uint32_t)se_winarg(c,3);if(c->error)return c->error;
   if(instances||instance_count)return stop(c);
   const unsigned want=slot==11?21u:slot==9?22u:slot==69?23u:slot==23?27u:slot==60?28u:29u;
   void*native=nullptr;
   if(shader){int index=bfl_object(shader);if(index<0||objects[index].role!=want)return stop(c);native=objects[index].native;}
   switch(slot){case 11:context->VSSetShader(static_cast<ID3D11VertexShader*>(native),nullptr,0);break;case 9:context->PSSetShader(static_cast<ID3D11PixelShader*>(native),nullptr,0);break;
   case 69:context->CSSetShader(static_cast<ID3D11ComputeShader*>(native),nullptr,0);break;case 23:context->GSSetShader(static_cast<ID3D11GeometryShader*>(native),nullptr,0);break;case 60:context->HSSetShader(static_cast<ID3D11HullShader*>(native),nullptr,0);break;default:context->DSSetShader(static_cast<ID3D11DomainShader*>(native),nullptr,0);break;}
   return finish_fast(c,0,ret_ptr);
  }
  case 17:case 43:{ /* lean_ia17 */
   uint64_t guest=se_winarg(c,1);if(c->error)return c->error;
   void*native=nullptr;
   if(guest){int index=bfl_object(guest);if(index<0||objects[index].role!=(slot==17?26u:17u))return stop(c);native=objects[index].native;}
   if(slot==17)context->IASetInputLayout(static_cast<ID3D11InputLayout*>(native));else context->RSSetState(static_cast<ID3D11RasterizerState*>(native));
   return finish_fast(c,0,ret_ptr);
  }
  case 24:{ /* lean_ia24 */
   uint32_t topology=(uint32_t)se_winarg(c,1);if(c->error)return c->error;
   if(!topology||topology>D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ)return stop(c);
   context->IASetPrimitiveTopology((D3D11_PRIMITIVE_TOPOLOGY)topology);
   return finish_fast(c,0,ret_ptr);
  }
  case 18:{ /* lean_ia18 */
   uint32_t start=(uint32_t)se_winarg(c,1),count=(uint32_t)se_winarg(c,2);uint64_t array=se_winarg(c,3),strides=se_winarg(c,4),offsets=se_winarg(c,5);if(c->error)return c->error;
   if(start>=D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT||count>D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT-start||(count&&(!array||!strides||!offsets)))return stop(c);
   if(!count){context->IASetVertexBuffers(start,0,nullptr,nullptr,nullptr);return finish_fast(c,0,ret_ptr);}
   if(count>bfl_max_array64)return SE64_BFL_DECLINE;
   ID3D11Buffer*natives[bfl_max_array64];UINT s[bfl_max_array64],f[bfl_max_array64];uint64_t guests[bfl_max_array64];
   const uint8_t*e=se_ptr(c,array,(size_t)count*8,0);if(!e)return c->error;const uint8_t*se=se_ptr(c,strides,(size_t)count*4,0);if(!se)return c->error;const uint8_t*of=se_ptr(c,offsets,(size_t)count*4,0);if(!of)return c->error;
   for(uint32_t i=0;i<count;++i){__builtin_memcpy(&guests[i],e+(size_t)i*8,8);__builtin_memcpy(&s[i],se+(size_t)i*4,4);__builtin_memcpy(&f[i],of+(size_t)i*4,4);} /* = the three memcpy */
   for(uint32_t i=0;i<count;++i){const uint64_t g=guests[i];if(!g){natives[i]=nullptr;continue;}int index=bfl_object(g);if(index<0||!((index>=4&&index<8)||objects[index].role==18))return stop(c);natives[i]=static_cast<ID3D11Buffer*>(objects[index].native);}
   context->IASetVertexBuffers(start,count,natives,s,f);
   return finish_fast(c,0,ret_ptr);
  }
  default:{ /* 19: lean_ia19 */
   uint64_t guest=se_winarg(c,1);uint32_t format=(uint32_t)se_winarg(c,2),offset=(uint32_t)se_winarg(c,3);if(c->error)return c->error;
   ID3D11Buffer*native=nullptr;
   if(guest){int index=bfl_object(guest);if(index<0||!((index>=4&&index<8)||objects[index].role==18))return stop(c);native=static_cast<ID3D11Buffer*>(objects[index].native);
    if(format!=DXGI_FORMAT_R16_UINT&&format!=DXGI_FORMAT_R32_UINT)return stop(c);}
   context->IASetIndexBuffer(native,(DXGI_FORMAT)format,offset);
   return finish_fast(c,0,ret_ptr);
  }
  }
 }
