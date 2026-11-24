#!/usr/bin/env python3
"""First original C++ startup callbacks, continuing through the four C ones.

SetUnhandledExceptionFilter stores and returns an actual guest filter token;
this is registration, not implemented Windows exception dispatch. New-mode
configuration is real state, not proof of malloc/new or low-memory recovery.
"""
import argparse,struct
from pathlib import Path
from unicorn import x86_const as ux
from lift import Function,constant
import win_initializers as win

BASE,SIZE=win.BASE,win.SIZE
SEEDS=(0x14153c6b8,0x1401092f8)
BOUNDARY=0x140007b90
STOP_DESCRIPTION='explicit SE_TARGET at third C++ initializer after all four C and first two C++ callbacks'
FRONTIER_DESCRIPTION='third C++ initializer untranslated; exception filter registration only, no SEH delivery/game boot'

def extend(im,functions):
    roots=win.extend(im,functions)
    seen={f.address for f in functions};bounds={a:b for a,b,_ in im.unwind_ranges()};todo=list(SEEDS)
    while todo:
        a=todo.pop()
        if a in seen:continue
        if len(seen)>=128:raise ValueError('C++ initializer closure budget')
        f=Function(im,a,bounds.get(a),max_instructions=512,allow_calls=True,allow_tail=True,allow_indirect_calls=True)
        functions.append(f);seen.add(a);todo.extend(sorted(f.calls|f.tails))
    return roots+list(SEEDS)

def driver_extra(driver):
    driver=driver.replace('/* EXTRA_OUTPUT */','if(fwrite(&win.unhandled_filter,1,8,output)!=8)return 5;\n/* EXTRA_OUTPUT */')
    return win.driver_extra(driver)

class Oracle(win.Oracle):
    expected_completed=win.Oracle.expected_completed+list(SEEDS)
    tail_size=win.Oracle.tail_size+8
    def __init__(self,im,uc,bindings,functions):
        super().__init__(im,uc,bindings,functions)
        self.cpp_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in ('SetUnhandledExceptionFilter','_set_new_mode')}
    def setup(self):
        super().setup();self.unhandled_filter=0
    def dispatch_lines(self):
        result=super().dispatch_lines()
        for a,name in self.cpp_imports.items():
            call='se_win_import(c,&win,SE_WIN_SET_EXCEPTION_FILTER)' if name=='SetUnhandledExceptionFilter' else 'se_crt_import(c,&crt,SE_CRT_NEW_MODE)'
            result.append(f'case {constant(a)}:return {call};')
        return result
    def hook(self,address):
        name=self.cpp_imports.get(address)
        if name is None:return super().hook(address)
        self.service_hits.add(name);arg=self.uc.reg_read(ux.UC_X86_REG_RCX)
        if name=='SetUnhandledExceptionFilter':result=self.unhandled_filter;self.unhandled_filter=arg
        else:
            if arg not in (0,1):raise AssertionError('unexpected original new mode')
            result=self.read(BASE+40,4);self.write(BASE+40,arg,4)
        self.ret(result);return True
    def tail(self):return struct.pack('<Q',self.unhandled_filter)+super().tail()

if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=2560)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='cpp_initializers')
    else:check(a.directory,a.actual,a.output)
