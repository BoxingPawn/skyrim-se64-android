#!/usr/bin/env python3
"""Original C initializer slice with injected stateful CRT service contracts.

This is not an original-Windows-UCRT execution oracle. Actual SE instructions
run in Unicorn; documented startup services are independently supplied in
Python, and compared with the C bridge. Contract tests cover bridge failure,
iteration, callback ABI, registration and argument/environment state.
"""
import argparse
from pathlib import Path
import struct

from capstone import x86
from unicorn import x86_const as ux
from lift import Function,constant

BASE=0x500000000
SIZE=262144
RESUME=0x7002000000
BOUNDARY=0x14153bcf8
SEEDS=(0x14153c5f0,0x14153c6a8,0x14154e190)
STOP_DESCRIPTION='explicit SE_TARGET at third initializer entry after two completed callbacks'
FRONTIER_DESCRIPTION='third initializer requires Windows synchronization/module services; not skipped'
SERVICES={name:index for index,name in enumerate(('_initterm','_initterm_e','_set_app_type','_set_fmode',
    '__p__commode','_crt_atexit','_configure_narrow_argv','_initialize_narrow_environment',
    '_configthreadlocale','__setusermatherr','InitializeSListHead',
    '_initialize_onexit_table','_register_onexit_function'))}


def extend(im,functions):
    bounds={a:b for a,b,_ in im.unwind_ranges()};seen={f.address for f in functions};todo=list(SEEDS)
    while todo:
        a=todo.pop()
        if a in seen or a==0x14153ce74:continue # actual fatal path remains explicit untranslated error
        if len(seen)>=128:raise ValueError('initializer closure budget')
        f=Function(im,a,bounds.get(a),max_instructions=512,allow_calls=True,allow_tail=True,allow_indirect_calls=True)
        functions.append(f);seen.add(a);todo.extend(sorted(f.calls|f.tails))
    return list(SEEDS)


def driver_extra(driver):
    includes='#include "crt.h"\nstatic _Thread_local SeCrt crt;'
    setup='''if(n>3){
        const char *argv[]={"SkyrimSE.exe","--se64-oracle",NULL};
        const char *env[]={"SE64_TEST=1",NULL};
        se_crt_setup(c,&crt,r[3].base,r[3].size,argv,env);
    }'''
    output='if(fwrite(c.xmm,1,sizeof(c.xmm),output)!=sizeof(c.xmm)||fwrite(crt_memory,1,sizeof(crt_memory),output)!=sizeof(crt_memory))return 5;'
    replacements={'EXTRA_INCLUDES':includes,'EXTRA_INITIALIZE':setup,'EXTRA_BUFFERS':f',crt_memory[{SIZE}]',
                  'EXTRA_REGIONS':',{UINT64_C(0x500000000),sizeof(crt_memory),crt_memory,1}','EXTRA_OUTPUT':output}
    for marker,value in replacements.items():driver=driver.replace('/* '+marker+' */',value)
    return driver


class Oracle:
    expected_completed=list(SEEDS[:2])
    tail_size=SIZE+256
    def __init__(self,im,uc,bindings,functions):
        self.uc=uc;self.frames=[];self.completed=[];self.service_hits=set();self.all_completed=set()
        self.imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in SERVICES}
        self.extra_globals=set()
        # InitializeSListHead's original argument is a RIP-relative global.
        f=next(f for f in functions if f.address==0x14153c5d4)
        ins=next(i for i in f.instructions.values()if i.mnemonic=='lea')
        operand=ins.operands[1]
        if operand.type!=x86.X86_OP_MEM or operand.mem.base!=x86.X86_REG_RIP:raise ValueError('unexpected SList layout')
        self.slist=ins.address+ins.size+operand.mem.disp
        self.extra_globals.update((self.slist,self.slist+8))
        # The original stdio-options helpers return global addresses; their
        # callers perform indirect OR stores which have no RIP operand.
        for target in (0x14010f910,0x1402d03f0):
            ins=im.decode(target);operand=ins.operands[1]
            if ins.mnemonic!='lea' or operand.type!=x86.X86_OP_MEM or operand.mem.base!=x86.X86_REG_RIP:
                raise ValueError('unexpected original stdio-options pointer helper')
            self.extra_globals.add((ins.address+ins.size+operand.mem.disp)&~7)
        uc.mem_map(BASE,SIZE);uc.mem_map(RESUME,4096);uc.mem_write(RESUME,b'\x90')

    def read(self,a,n=8):return int.from_bytes(self.uc.mem_read(a,n),'little')
    def write(self,a,v,n=8):self.uc.mem_write(a,int(v).to_bytes(n,'little'))
    def setup(self):
        self.frames=[];self.completed=[];u=self.uc;u.mem_write(BASE,bytes(SIZE));self.cursor=0x20100
        self.write(BASE+4,0x4000,4);self.write(BASE+16,2,4)
        def vector(strings):
            self.cursor=(self.cursor+7)//8*8;head=BASE+self.cursor;self.cursor+=(len(strings)+1)*8
            for i,string in enumerate(strings):
                address=BASE+self.cursor;data=string.encode()+b'\0';u.mem_write(address,data);self.cursor+=len(data)
                self.write(head+i*8,address)
            self.write(head+len(strings)*8,0);return head
        argv=vector(['SkyrimSE.exe','--se64-oracle']);env=vector(['SE64_TEST=1'])
        self.write(BASE+0x20040,2,4);self.write(BASE+0x20048,argv);self.write(BASE+0x20050,env)
        for i in range(16):u.reg_write(getattr(ux,'UC_X86_REG_XMM'+str(i)),0)

    def dispatch_lines(self):
        return [f'case {constant(a)}:return se_crt_import(c,&crt,{SERVICES[name]});'for a,name in self.imports.items()]

    def ret(self,value=0):
        u=self.uc;rsp=u.reg_read(ux.UC_X86_REG_RSP);target=self.read(rsp)
        u.reg_write(ux.UC_X86_REG_RAX,value);u.reg_write(ux.UC_X86_REG_RSP,rsp+8);u.reg_write(ux.UC_X86_REG_RIP,target)

    def next_callback(self):
        u=self.uc;frame=self.frames[-1]
        for address in frame['addresses']:
            target=self.read(address)
            if not target:continue
            frame['active']=target;saved=frame['rsp'];self.write(saved-48,RESUME)
            u.reg_write(ux.UC_X86_REG_RSP,saved-48);u.reg_write(ux.UC_X86_REG_RIP,target);return
        self.frames.pop();self.ret(0)

    def hook(self,address):
        u=self.uc
        if address==RESUME:
            if not self.frames:raise AssertionError('unexpected callback return')
            frame=self.frames[-1];target=frame['active'];self.completed.append(target);self.all_completed.add(target)
            if u.reg_read(ux.UC_X86_REG_RSP)!=frame['rsp']-40:raise AssertionError('callback corrupted RSP')
            u.reg_write(ux.UC_X86_REG_RSP,frame['rsp']);result=u.reg_read(ux.UC_X86_REG_EAX)
            if frame['errors']and result:self.frames.pop();self.ret(result)
            else:self.next_callback()
            return True
        name=self.imports.get(address)
        if name is None:return False
        self.service_hits.add(name);arg=u.reg_read(ux.UC_X86_REG_RCX);result=0
        if name in ('_initterm','_initterm_e'):
            end=u.reg_read(ux.UC_X86_REG_RDX)
            if arg>end or (arg|end)&7:raise AssertionError('invalid fixture initializer range')
            self.frames.append({'addresses':iter(range(arg,end,8)),'rsp':u.reg_read(ux.UC_X86_REG_RSP),'errors':name.endswith('_e')})
            self.next_callback();return True
        if name=='_set_app_type':self.write(BASE,arg&0xffffffff,4)
        elif name=='_set_fmode':
            mode=arg&0xffffffff
            if mode not in (0x4000,0x8000,0x10000):self.write(BASE+12,22,4);result=22
            else:self.write(BASE+4,mode,4)
        elif name=='__p__commode':result=BASE+8
        elif name=='_crt_atexit':
            count=self.read(BASE+56)
            if not arg or count>=16384:raise AssertionError('fixture exit registration failed')
            self.write(BASE+64+count*8,arg);self.write(BASE+56,count+1)
        elif name=='_configure_narrow_argv':
            mode=arg&0xffffffff
            if mode not in (0,1):raise AssertionError('unsupported fixture argv mode')
            self.write(BASE+20,self.read(BASE+0x20040,4)if mode else 0,4)
            self.write(BASE+24,self.read(BASE+0x20048)if mode else 0)
        elif name=='_initialize_narrow_environment':self.write(BASE+32,self.read(BASE+0x20050))
        elif name=='_configthreadlocale':
            mode=arg&0xffffffff;result=self.read(BASE+16,4)
            if mode not in (0,1,2):raise AssertionError('unsupported fixture locale mode')
            if mode:self.write(BASE+16,mode,4)
        elif name=='__setusermatherr':self.write(BASE+48,arg)
        elif name=='InitializeSListHead':
            if arg!=self.slist or arg&15:raise AssertionError('unexpected fixture SList')
            self.write(arg,0);self.write(arg+8,1) # 16-byte header format; API payload is provider-supplied
        elif name=='_initialize_onexit_table':
            if not arg:result=0xffffffff
            elif self.read(arg)==self.read(arg+16):
                for i in range(0,24,8):self.write(arg+i,0)
        elif name=='_register_onexit_function':
            first,last,end=(self.read(arg+i)for i in (0,8,16))
            if not first and not last and not end:
                self.cursor=(self.cursor+7)//8*8;first=last=BASE+self.cursor;self.cursor+=256;end=first+256
                self.write(arg,first);self.write(arg+16,end)
            if not BASE+0x20100<=first<=last<=end<=BASE+SIZE:raise AssertionError('invalid fixture onexit table')
            if last==end:result=0xffffffff
            else:self.write(last,u.reg_read(ux.UC_X86_REG_RDX));self.write(arg+8,last+8)
        else:raise AssertionError('missing service contract')
        self.ret(result);return True

    def tail(self):
        xmm=b''.join(int(self.uc.reg_read(getattr(ux,'UC_X86_REG_XMM'+str(i)))).to_bytes(16,'little')for i in range(16))
        return xmm+self.uc.mem_read(BASE,SIZE)


if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=1792)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':prepare(a.exe,a.directory,a.cases,initializers=True)
    else:check(a.directory,a.actual,a.output)
