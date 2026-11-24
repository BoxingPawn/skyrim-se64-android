#!/usr/bin/env python3
"""Generate synthetic non-LOCK XADD production bodies and test metadata."""
import argparse
from pathlib import Path
import lift
from insn_oracle64 import Image
from capstone import x86

CODES = ['0fc008', '660fc108', '0fc108', '480fc108',  # [rax],cl/cx/ecx/rcx
         '0fc0c8', '660fc1c8', '0fc1c8', '480fc1c8', # al/ax/eax/rax,cl/...
         '0fc000', '0fc020',                         # [rax],al/ah (address alias)
         '0fc0c0', '660fc1c0', '0fc1c0', '480fc1c0', # same register operands
         '0fc0e0', '0fc0c4',                         # al,ah / ah,al
         '450fc0c8', '66450fc1c8', '450fc1c8', '4d0fc1c8'] # r8*,r9*


def generate():
    lines=['/* Generated synthetic XADD bodies. No game bytes. */', '#include "runtime.h"']
    rows=[]
    for i, enc in enumerate(CODES):
        fn=lift.Function(Image(bytes.fromhex(enc+'0f0b')),0x1000)
        assert not fn.untranslated
        ins=fn.instructions[0x1000]
        dst,src=ins.operands
        si,sb,ss=fn.reg(ins,src)
        if dst.type==x86.X86_OP_REG:
            di,db,ds=fn.reg(ins,dst)
        else:
            di,db,ds=-1,dst.size*8,0
        name='se_xaddplain_%d'%i
        lines.append(fn.emit().replace('int se_f_1000(SeCpu *c) {', 'static int %s(SeCpu *c) {'%name,1))
        rows.append('{%s,%d,%d,%d,%d,%d,%d}'%(name,db,di,ds,si,ss,len(bytes.fromhex(enc))))
    lines.append('static const struct XaddForm {int(*body)(SeCpu*);unsigned bits;int dst;unsigned dshift,src,sshift,length;} xadd_forms[]={'+','.join(rows)+'};')
    # Existing atomic routes must remain claimed by their original providers.
    for enc in ('f00fc008','f0660fc108','f00fc108','f0480fc108'):
        fn=lift.Function(Image(bytes.fromhex(enc+'0f0b')),0x1000)
        assert not fn.untranslated
        assert 'atomic' in fn.statement(fn.instructions[0x1000])
    return '\n'.join(lines)+'\n'


if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--check',action='store_true')
    ap.add_argument('--output',type=Path,default=Path(__file__).with_name('xaddplain_bodies64.h'))
    args=ap.parse_args();content=generate()
    if args.check:
        assert args.output.read_text()==content,'stale XADD bodies'
    else:
        args.output.write_text(content)
    print('xaddplain: 20 production bodies + 4 existing LOCK routes PASS')
