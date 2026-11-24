"""Private original thread-name wrapper/filter AOT probe; no general SEH claim."""
from pathlib import Path
import argparse,json
from pe64 import Image
from lift import Function
from thread_name_scope import observed_scope
PIN='9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
def prepare(image,out):
 if image.sha256!=PIN:raise ValueError('pinned original required')
 scope=observed_scope(image);out.mkdir(parents=True,exist_ok=True)
 fs=[Function(image,a,max_instructions=64,max_span=1024,allow_calls=True,allow_tail=True,allow_indirect_calls=True)for a in (scope['wrapper'],scope['filter'])]
 if any(f.untranslated for f in fs):raise ValueError('complete wrapper/filter required')
 call=image.decode(scope['callsite']);iat=call.address+call.size+call.disp
 symbols=[x for d in image.imports()for x in d['symbols']];index=next(i for i,x in enumerate(symbols)if int(x['iat'],16)==iat and x['name']=='RaiseException');thunk=0x7001000000+index*16
 (out/'original-generated.c').write_text('#include "runtime.h"\n'+'\n'.join(f.emit()for f in fs))
 source=r'''
#include "thread_name_exception64.h"
#include "original-generated.c"
#include <stdlib.h>
#define require(x)do{if(!(x)){fprintf(stderr,"original name line%d: %s\n",__LINE__,#x);abort();}}while(0)
static unsigned raises,filters;static const SeThreadNameScope64 scope={SCOPE};
static int dispatch(SeCpu*c,uint64_t target){
 if(target==FILTER){++filters;return FILTER_FN(c);}
 if(target==THUNK){++raises;uint64_t args=se_winarg(c,3);require(se_load(c,args,4)==0x1000&&se_load(c,args+8,8)==UINT64_C(0x900000000));return se_thread_name_exception64(c,&scope);}
 return c->error=SE_TARGET;
}
int main(void){
 uint8_t stack[8192],names[128]={0},iat[8];memcpy(names,"SE64-owned-thread-probe",23);
 SeRegion r[]={{UINT64_C(0x300000000),sizeof(stack),stack,1},{UINT64_C(0x900000000),sizeof(names),names,0},{IAT,sizeof(iat),iat,0}};uint64_t thunk=THUNK;memcpy(iat,&thunk,8);
 for(unsigned test=0;test<32;++test){
  memset(stack,0xa5,sizeof(stack));SeCpu c={0};c.regions=r;c.region_count=3;c.dispatch=dispatch;c.step_limit=1000;c.call_limit=16;c.mxcsr=0x1f80;c.flags=2|ARITH;c.defined_flags=ARITH;c.last_error=123;
  for(unsigned i=0;i<16;++i)c.r[i]=UINT64_C(0xabcdef0000000000)+i;memset(c.xmm,0xa7,sizeof(c.xmm));c.r[4]=r[0].base+0x1808;c.r[1]=test?test:UINT32_MAX;c.r[2]=r[1].base;se_store(&c,c.r[4],UINT64_C(0x7fffff1234),8);SeCpu before=c;
  require(!WRAPPER_FN(&c)&&c.rip==UINT64_C(0x7fffff1234)&&c.r[4]==before.r[4]+8&&c.last_error==123&&c.mxcsr==before.mxcsr&&!memcmp(c.xmm,before.xmm,sizeof(c.xmm)));
  static const unsigned saved[]={3,5,6,7,12,13,14,15};for(unsigned j=0;j<8;++j)require(c.r[saved[j]]==before.r[saved[j]]);
 }
 require(raises==32&&filters==32);puts("{\"passed\":true,\"original_wrapper_calls\":32,\"original_filter_calls\":32,\"original_import_native_binding\":true,\"genuine_guest_return_slots\":true,\"nonvolatile_GPR_XMM_MXCSR_LastError_preserved\":true,\"not_full_original_startup_or_general_SEH\":true}");
}
'''
 values={'SCOPE':','.join('UINT64_C('+hex(scope[k])+')'for k in ('callsite','resume','begin','end','filter')),'FILTER_FN':fs[1].name,'WRAPPER_FN':fs[0].name,'FILTER':'UINT64_C('+hex(scope['filter'])+')','THUNK':'UINT64_C('+hex(thunk)+')','IAT':'UINT64_C('+hex(iat)+')'}
 for k in ('FILTER_FN','WRAPPER_FN','SCOPE','FILTER','THUNK','IAT'):source=source.replace(k,values[k])
 (out/'original-check.c').write_text(source);(out/'scope.json').write_text(json.dumps({k:hex(v)for k,v in scope.items()},indent=2)+'\n')
if __name__=='__main__':
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('image',type=Path);p.add_argument('output',type=Path);a=p.parse_args();prepare(Image(a.image),a.output)
