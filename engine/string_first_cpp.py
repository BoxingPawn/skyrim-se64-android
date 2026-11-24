#!/usr/bin/env python3
"""First original string intern and fourth C++ initializer, full entry prefix."""
import argparse,json,hashlib
from lift import constant
from win_initializers import rip_target
from unicorn import x86_const as ux
from pathlib import Path
import heap_complete_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x140007c00
instruction_budget=previous.instruction_budget
support_files=previous.support_files
STOP_DESCRIPTION='explicit SE_TARGET at fifth original C++ callback, after fourth callback/string intern completes'
FRONTIER_DESCRIPTION='four original C/four C++ callbacks only; remaining initializers/WinMain/game boot open'
extend=previous.extend
prepare_image=previous.prepare_image
driver_extra=previous.driver_extra
finalize_driver=previous.finalize_driver
class Oracle(previous.Oracle):
    expected_completed=previous.Oracle.expected_completed+[0x140007bd0]
    def __init__(self,im,uc,bindings,functions):
        super().__init__(im,uc,bindings,functions)
        self.memcpy_imports={int(b['thunk'],16)for b in bindings if b['name']=='memcpy'}
        self.string_destination=rip_target(im,0x140007bdb);source=rip_target(im,0x140007bd4)
        data=bytearray()
        for i in range(4096):
            value=im.read(source+i,1);data+=value
            if value==b'\0':break
        else:raise AssertionError('original first literal length')
        self.first_literal=bytes(data)
    def dispatch_lines(self):
        return super().dispatch_lines()+[f'case {constant(a)}:return se_crt_import(c,&crt,SE_CRT_MEMCPY);'for a in self.memcpy_imports]
    def hook(self,address):
        if address in self.memcpy_imports:
            u=self.uc;dest=u.reg_read(ux.UC_X86_REG_RCX);source=u.reg_read(ux.UC_X86_REG_RDX);n=u.reg_read(ux.UC_X86_REG_R8)
            if n:
                if source<dest+n and dest<source+n:raise AssertionError('original memcpy overlap outside contract')
                if previous.VM<=dest<previous.VM+previous.VM_SIZE:self.check_vm(dest,n)
                if previous.VM<=source<previous.VM+previous.VM_SIZE:self.check_vm(source,n)
                u.mem_write(dest,bytes(u.mem_read(source,n)))
            self.service_hits.add('memcpy');self.ret(dest);return True
        return super().hook(address)
    def tail(self):
        pointer=self.read(self.string_destination,8)
        self.check_vm(pointer,len(self.first_literal))
        if bytes(self.uc.mem_read(pointer,len(self.first_literal)))!=self.first_literal:raise AssertionError('original interned string differs from source literal')
        return super().tail()
if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=8)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='string_first_cpp',entry_only=True)
    else:check(a.directory,a.actual,a.output)
