#!/usr/bin/env python3
"""Four original C initializers, native synchronization and export contracts.

Original SE instructions execute in Unicorn; Win32 services below are declared
independent contract fixtures, not execution of Windows DLL implementations.
"""
import argparse
import struct
from pathlib import Path
from capstone import x86
from unicorn import x86_const as ux
from lift import Function,constant
import crt_initializers as crt
from crt_prefix import TEB

BASE,SIZE=crt.BASE,crt.SIZE
THIRD=0x14153bcf8
BOUNDARY=0x14153c6b8
MODULE=0x7100000000
LOGICAL_PROCESSORS=8
LOGICAL_PROCESSOR_CALLS=[]
EXPORTS={name:0x7001010000+16*i for i,name in enumerate(
    ('InitializeConditionVariable','SleepConditionVariableCS','WakeAllConditionVariable',
     'GetLogicalProcessorInformation'))}
WIN_SERVICES={name:index for index,name in enumerate(('InitializeCriticalSectionAndSpinCount',
    'EnterCriticalSection','LeaveCriticalSection','TryEnterCriticalSection','InitializeConditionVariable',
    'SleepConditionVariableCS','WakeAllConditionVariable','WakeConditionVariable',
    'GetModuleHandleW','GetProcAddress','GetLastError','SetLastError'))}
# Preserve the existing service ids 12..14 (SetUnhandledExceptionFilter,
# InitializeCriticalSection, DeleteCriticalSection); the new native case is 15.
WIN_SERVICES['GetLogicalProcessorInformation']=15
support_files=('logical_processor_info64.h',)
STOP_DESCRIPTION='explicit SE_TARGET at first C++ initializer after all four original C callbacks'
FRONTIER_DESCRIPTION='first C++ initializer is untranslated, not skipped; no WinMain/game boot'

def rip_target(im,address):
    i=im.decode(address);op=i.operands[1]
    if i.mnemonic!='lea' or op.type!=x86.X86_OP_MEM or op.mem.base!=x86.X86_REG_RIP:
        raise ValueError('unexpected original address operand')
    return i.address+i.size+op.mem.disp

def extend(im,functions):
    roots=crt.extend(im,functions)
    start,end=rip_target(im,0x14153c758),rip_target(im,0x14153c751)
    entries=struct.unpack('<'+'Q'*((end-start)//8),im.read(start,end-start))
    if next(a for a in entries if a)!=BOUNDARY:raise ValueError('C++ table frontier changed')
    i=im.decode(0x14153bdb1);slot=i.address+i.size+i.operands[0].mem.disp
    guard=struct.unpack('<Q',im.read(slot,8))[0]
    if guard!=0x1415b8b00 or im.decode(guard).op_str!='rax':raise ValueError('unexpected CFG dispatch guard')
    seen={f.address for f in functions};bounds={a:b for a,b,_ in im.unwind_ranges()}
    todo=[THIRD,guard,0x14153dfe6]
    while todo:
        a=todo.pop()
        if a in seen or a==0x14153ce74:continue
        if len(seen)>=128:raise ValueError('initializer closure budget')
        f=Function(im,a,None if a==THIRD else bounds.get(a),max_instructions=512,
                   allow_calls=True,allow_tail=True,allow_indirect_calls=True)
        functions.append(f);seen.add(a);todo.extend(sorted(f.calls|f.tails))
    return roots+[THIRD]

def driver_extra(driver):
    setup='''if(n>3){
        if(win_ready&&se_win_destroy(&win))abort();
        if(se_win_setup(&win,r[0].base))abort();win_ready=1;win.thread_id=fixture_thread;
        win.logical_processor_count=%du;
        %s
    }'''%(LOGICAL_PROCESSORS,'\n        '.join(f'if(!se_win_export(&win,"{name}",{constant(a)}))abort();'for name,a in EXPORTS.items()))
    driver=driver.replace('/* EXTRA_INCLUDES */','#include "win64.h"\n#include "logical_processor_info64.h"\nstatic _Thread_local SeWin win;\nstatic _Thread_local int win_ready;\n/* EXTRA_INCLUDES */')
    driver=driver.replace('/* EXTRA_INITIALIZE */',setup+'\n/* EXTRA_INITIALIZE */')
    driver=driver.replace('/* EXTRA_FINALIZE */','if(win_ready&&se_win_destroy(&win))abort();win_ready=0;')
    return crt.driver_extra(driver)

class Oracle(crt.Oracle):
    expected_completed=[crt.SEEDS[0],crt.SEEDS[1],THIRD,crt.SEEDS[2]]
    def __init__(self,im,uc,bindings,functions):
        LOGICAL_PROCESSOR_CALLS.clear()
        super().__init__(im,uc,bindings,functions)
        self.logical_processor_calls=LOGICAL_PROCESSOR_CALLS
        self.image_base=im.base
        self.win_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in WIN_SERVICES}
        self.win_imports.update({a:name for name,a in EXPORTS.items()})
        self.cs=rip_target(im,0x14153bd16);self.cv=rip_target(im,0x14153bda7)
        self.extra_globals.update(range(self.cs,self.cs+40,8));self.extra_globals.add(self.cv)
        uc.mem_map(0x7001010000,4096)
    def setup(self):
        super().setup();self.cs_initialized=False;self.cs_depth=0
    def dispatch_lines(self):
        return super().dispatch_lines()+[f'case {constant(a)}:return se_win_import(c,&win,{WIN_SERVICES[name]});'for a,name in self.win_imports.items()]
    def string(self,address,wide=False):
        step=2 if wide else 1
        data=[]
        for i in range(128):
            value=self.read(address+i*step,step)
            if not value:return ''.join(data)
            data.append(chr(value))
        raise AssertionError('unterminated service name')
    def hook(self,address):
        name=self.win_imports.get(address)
        if name is None:return super().hook(address)
        self.service_hits.add(name);a=self.uc.reg_read(ux.UC_X86_REG_RCX);b=self.uc.reg_read(ux.UC_X86_REG_RDX);result=0
        if name=='InitializeCriticalSectionAndSpinCount':
            if a!=self.cs or b!=4000 or self.cs_initialized:raise AssertionError('unexpected original CS initialization')
            for i in range(0,40,8):self.write(a+i,0)
            self.write(a+8,0xffffffff,4);self.write(a+32,b);self.cs_initialized=True;result=1
        elif name=='GetModuleHandleW':
            if not a:result=self.image_base
            elif self.string(a,True).lower()in ('kernel32.dll','kernel32','kernelbase.dll','api-ms-win-core-synch-l1-2-0.dll'):result=MODULE
            else:raise AssertionError('unimplemented original module')
        elif name=='GetProcAddress':
            if a!=MODULE:raise AssertionError('unexpected module handle')
            result=EXPORTS[self.string(b)]
        elif name=='GetLogicalProcessorInformation':
            if not b:raise AssertionError('original logical-processor length pointer is NULL')
            needed=(LOGICAL_PROCESSORS+2)*32;length=self.read(b,4)
            return_address=self.read(self.uc.reg_read(ux.UC_X86_REG_RSP))
            if not return_address:raise AssertionError('missing original Win64 return address')
            if not a or length<needed:
                try:self.uc.mem_read(b,4);self.uc.mem_read(TEB+0x68,4)
                except Exception as error:raise AssertionError('original logical-processor size-query pointer outside mapped guest memory')from error
                self.write(b,needed,4);self.write(TEB+0x68,122,4);result=0
                self.logical_processor_calls.append({'buffer':hex(a),'length_pointer':hex(b),'input_length':length,
                    'required_length':needed,'result':0,'last_error':122})
            else:
                records=bytearray(needed)
                for i in range(LOGICAL_PROCESSORS):struct.pack_into('<Q',records,i*32,1<<i)
                mask=(1<<LOGICAL_PROCESSORS)-1
                struct.pack_into('<QI',records,LOGICAL_PROCESSORS*32,mask,1)
                struct.pack_into('<QI',records,(LOGICAL_PROCESSORS+1)*32,mask,3)
                try:self.uc.mem_read(a,needed);self.uc.mem_read(b,4)
                except Exception as error:raise AssertionError('original logical-processor buffer outside mapped guest memory')from error
                self.uc.mem_write(a,bytes(records))
                self.write(b,needed,4);result=1
                self.logical_processor_calls.append({'buffer':hex(a),'length_pointer':hex(b),'input_length':length,
                    'required_length':needed,'result':1,'last_error':self.read(TEB+0x68,4)})
            # Record that the genuine import return is mapped before the base
            # RET helper consumes it. The bytes/registers are compared by the
            # strict prefix record, not inferred from this diagnostic note.
        elif name=='InitializeConditionVariable':
            if a!=self.cv:raise AssertionError('unexpected original CV initialization')
            self.write(a,0)
        elif name in ('EnterCriticalSection','LeaveCriticalSection'):
            if a!=self.cs or not self.cs_initialized:raise AssertionError('unexpected original CS address')
            if name=='EnterCriticalSection':self.cs_depth+=1
            else:
                if not self.cs_depth:raise AssertionError('unowned fixture CS release')
                self.cs_depth-=1
            self.write(a+8,self.cs_depth-1 if self.cs_depth else 0xffffffff,4)
            self.write(a+12,self.cs_depth,4);self.write(a+16,self.fixture_thread_id if self.cs_depth else 0)
        elif name=='WakeAllConditionVariable':
            if a!=self.cv:raise AssertionError('unexpected original CV wake address')
            # No waiter exists in the single-thread original-code fixtures.
            # Actual waiting/waking behavior is exercised by native contracts.
        else:raise AssertionError('original prefix reached service outside declared single-thread fixtures: '+name)
        self.ret(result);return True

if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=2048)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True)
    else:check(a.directory,a.actual,a.output)
