#!/usr/bin/env python3
"""Lift authored AMD64 arithmetic/memory/LOCK/SIMD fixtures, never game bytes."""
from pathlib import Path
import sys,json
from generate_mul64_check import SyntheticImage,load_function
from cached_tls64 import cached_tls_header64,configure_cached_tls_module64
FORMS=['4801c84829d04831f348c1c311490fafd84d01dac3','488b074803470848894710488b57104831d64d01dac3','f0480fc10f488757084d01dac3','f30f6f07660fefc1660ffec2f30f7f47204d01dac3']
def generate(output):
 out=Path(output);out.mkdir(parents=True,exist_ok=True);src=Path(__file__).resolve().parent;Function=load_function(src/'lift.py');parts=['#include "body_abi64.h"']
 for i,code in enumerate(FORMS):
  f=Function(SyntheticImage(bytes.fromhex(code)),0x1000,max_span=128)
  assert not f.untranslated
  parts.append(f.emit().replace(f.name,'buildopt_lifted_'+str(i)))
 header,names=cached_tls_header64((src/'runtime.h').read_text(),(src/'scalar_memory64.h').read_text());(out/'cached_tls_helpers64.h').write_text(header)
 derived,_=configure_cached_tls_module64('\n'.join(parts),names)
 derived+='\nint buildopt_run64(SeCpu*c,SeBodyTls64*t,unsigned mode,uint64_t count){(void)t;(void)count;switch(mode){'+''.join('case %d:return buildopt_lifted_%d(c);'%(i,i)for i in range(len(FORMS)))+'default:return SE_TARGET;}}\n'
 meta=(src/'bench_android_build64.c').read_text().split('const uint64_t buildopt_layout64[]=',1)[1]
 derived+='\nconst uint64_t buildopt_layout64[]='+meta+'\nconst uint64_t buildopt_extra64[]={offsetof(SeCpu,rip),offsetof(SeCpu,xmm),offsetof(SeCpu,mxcsr)};\n'
 (out/'fixture.c').write_text(derived);(out/'instructions.json').write_text(json.dumps(FORMS)+'\n');print('AUTHORED_LIFTED_FIXTURES',len(FORMS))
if __name__=='__main__':generate(sys.argv[1])
