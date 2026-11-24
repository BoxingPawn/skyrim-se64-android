#!/usr/bin/env python3
"""First original game-object registration, after C and CRT C++ initialization."""
import argparse
from pathlib import Path
from unicorn import x86_const as ux
from lift import Function,constant
import cpp_initializers as cpp
from win_initializers import rip_target

BASE,SIZE=cpp.BASE,cpp.SIZE
ROOT=0x140007b90
BOUNDARY=0x140007bd0
STOP_DESCRIPTION='explicit SE_TARGET at fourth C++ initializer after four C and three C++ callbacks'
FRONTIER_DESCRIPTION='fourth C++ callback needs string pool/heap; no WinMain/game boot or SEH delivery'

def extend(im,functions):
    roots=cpp.extend(im,functions)
    seen={f.address for f in functions};bounds={a:b for a,b,_ in im.unwind_ranges()};todo=[ROOT]
    while todo:
        a=todo.pop()
        if a in seen:continue
        if len(seen)>=128:raise ValueError('static initializer closure budget')
        f=Function(im,a,bounds.get(a),max_instructions=512,allow_calls=True,allow_tail=True,allow_indirect_calls=True)
        functions.append(f);seen.add(a);todo.extend(sorted(f.calls|f.tails))
    return roots+[ROOT]

driver_extra=cpp.driver_extra

class Oracle(cpp.Oracle):
    expected_completed=cpp.Oracle.expected_completed+[ROOT]
    def __init__(self,im,uc,bindings,functions):
        super().__init__(im,uc,bindings,functions)
        self.memset_imports={int(b['thunk'],16)for b in bindings if b['name']=='memset'}
        if len(self.memset_imports)!=1:raise ValueError('unexpected memset import bindings')
        # Decode the actual bounded class-registry array. Its element stores
        # are indirect [rsi+rax*8], so RIP-write discovery alone misses them.
        self.registry=rip_target(im,0x1401dd566)
        self.extra_globals.update(range(self.registry,self.registry+0x450,8))
    def dispatch_lines(self):
        return super().dispatch_lines()+[f'case {constant(a)}:return se_crt_import(c,&crt,SE_CRT_MEMSET);'for a in self.memset_imports]
    def hook(self,address):
        if address not in self.memset_imports:return super().hook(address)
        self.service_hits.add('memset');u=self.uc
        dest=u.reg_read(ux.UC_X86_REG_RCX);value=u.reg_read(ux.UC_X86_REG_RDX)&255;n=u.reg_read(ux.UC_X86_REG_R8)
        if dest!=self.registry or n!=0x450:raise AssertionError('unexpected original class registry memset')
        u.mem_write(dest,bytes([value])*n);self.ret(dest);return True

if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=2816)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='static_cpp_initializers')
    else:check(a.directory,a.actual,a.output)
