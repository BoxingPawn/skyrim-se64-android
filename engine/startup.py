#!/usr/bin/env python3
"""Bounded original SE entry/security initialization -> untranslated CRT proof.

Four OS calls use deterministic injectable providers in BOTH original-code and
translated execution. This is a startup slice, not a boot or Windows test.
"""
import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import unicorn
from unicorn import x86_const as ux
from capstone import x86
from pe64 import Image
from loader import LoadedImage
from lift import Function,constant
from differential import UC_REGS,ARITH

STACK=0x300000000
STOP=0x7000000000
SIZE=22*8+16384
SERVICES={'GetSystemTimeAsFileTime':0,'GetCurrentThreadId':1,'GetCurrentProcessId':2,'QueryPerformanceCounter':3}


def prepare(exe,directory,count):
    im=Image(exe);bounds={lo:hi for lo,hi,_ in im.unwind_ranges()}
    entry=Function(im,im.entry,bounds.get(im.entry),allow_calls=True,allow_tail=True)
    if len(entry.calls)!=1 or len(entry.tails)!=1:raise ValueError('unsupported entry layout')
    security=Function(im,next(iter(entry.calls)),bounds.get(next(iter(entry.calls))),allow_calls=True,allow_indirect_calls=True)
    crt=next(iter(entry.tails))
    cookie=None;writes=set();slots=set()
    for ins in sorted(security.instructions.values(),key=lambda i:i.address):
        for j,operand in enumerate(ins.operands):
            if operand.type==x86.X86_OP_MEM and operand.mem.base==x86.X86_REG_RIP:
                address=ins.address+ins.size+operand.mem.disp
                if ins.mnemonic=='call':slots.add(address)
                elif ins.mnemonic=='mov' and j==1 and cookie is None:cookie=address
                elif ins.mnemonic=='mov' and j==0:writes.add(address)
    if cookie is None or cookie not in writes or len(writes)!=2:raise ValueError('unsupported security cookie layout')
    complement=next(iter(writes-{cookie}))
    loaded=LoadedImage(im);bindings=loaded.bind_imports()
    relevant={int(b['thunk'],16):SERVICES[b['name']]for b in bindings if int(b['iat'],16)in slots and b['dll'].lower()=='kernel32.dll' and b['name']in SERVICES}
    if len(relevant)!=4:raise ValueError('startup import set not fully implemented')
    directory.mkdir(parents=True,exist_ok=True);(directory/'image.bin').write_bytes(loaded.data)
    (directory/'startup.c').write_text('#include "runtime.h"\n'+entry.emit()+'\n'+security.emit()+'\n')
    driver=Path(__file__).with_name('startup_driver.c').read_text()
    values={'IMAGE_BASE':im.base,'ENTRY':im.entry,'CRT':crt,'COOKIE':cookie,'COMPLEMENT':complement}
    for name,value in values.items():driver=driver.replace('/* '+name+' */',constant(value))
    dispatch='\n'.join([f'case {constant(f.address)}:return {f.name}(c);'for f in (entry,security)]+
                       [f'case {constant(a)}:return se_startup_import(c,&platform,{service});'for a,service in relevant.items()])
    driver=driver.replace('/* DISPATCH */',dispatch);(directory/'driver.c').write_text(driver)
    for name in ('runtime.h','abi.h','platform_posix.h'):(directory/name).write_bytes(Path(__file__).with_name(name).read_bytes())
    uc=unicorn.Uc(unicorn.UC_ARCH_X86,unicorn.UC_MODE_64)
    uc.mem_map(im.base,(len(loaded.data)+4095)//4096*4096);uc.mem_write(im.base,bytes(loaded.data))
    uc.mem_map(STACK,16384);uc.mem_map(0x7001000000,16384)
    current=[];hits=set()
    def api_hook(cpu,address,_size,_data):
        if address not in relevant:return
        kind=relevant[address];hits.add(kind)
        if kind in (0,3):
            pointer=cpu.reg_read(ux.UC_X86_REG_RCX)
            cpu.mem_write(pointer,struct.pack('<Q',current[1 if kind==0 else 4]));result=0 if kind==0 else 1
        else:result=current[2 if kind==1 else 3]&0xffffffff
        cpu.reg_write(ux.UC_X86_REG_RAX,result)
        rsp=cpu.reg_read(ux.UC_X86_REG_RSP);resume=struct.unpack('<Q',cpu.mem_read(rsp,8))[0]
        cpu.reg_write(ux.UC_X86_REG_RSP,rsp+8);cpu.reg_write(ux.UC_X86_REG_RIP,resume)
    uc.hook_add(unicorn.UC_HOOK_CODE,api_hook)
    rng=random.Random(0x5345424f4f54);default=struct.unpack('<Q',im.read(cookie,8))[0]
    with (directory/'input.bin').open('wb')as inputs,(directory/'expected.bin').open('wb')as expected:
        for case in range(count):
            initial=[default,0,1,0xffffffffffffffff][case%4]if case<32 else (default if case%2==0 else rng.getrandbits(64))
            current[:]=[initial,rng.getrandbits(64),rng.getrandbits(32),rng.getrandbits(32),rng.getrandbits(64)]
            stack=bytearray(16384);struct.pack_into('<Q',stack,0x2008,STOP)
            uc.mem_write(STACK,bytes(stack));uc.mem_write(cookie,struct.pack('<Q',initial));uc.mem_write(complement,bytes(8))
            for reg in UC_REGS:uc.reg_write(reg,0)
            uc.reg_write(ux.UC_X86_REG_RSP,STACK+0x2008);uc.reg_write(ux.UC_X86_REG_RFLAGS,2)
            uc.emu_start(im.entry,crt,count=4096)
            if uc.reg_read(ux.UC_X86_REG_RIP)!=crt:raise AssertionError('original did not reach CRT boundary')
            regs=[uc.reg_read(r)for r in UC_REGS]
            result=struct.pack('<22Q',3,crt,uc.reg_read(ux.UC_X86_REG_RFLAGS),ARITH,*regs,
                               struct.unpack('<Q',uc.mem_read(cookie,8))[0],struct.unpack('<Q',uc.mem_read(complement,8))[0])
            inputs.write(struct.pack('<5Q',*current));expected.write(result+uc.mem_read(STACK,16384))
    manifest={'input_sha256':im.sha256,'entry':hex(im.entry),'security_init':hex(security.address),'crt_boundary':hex(crt),
              'cases':count,'oracle':'Unicorn x86-64 '+unicorn.__version__,'fixture_providers':list(SERVICES),
              'services_executed':len(hits),'cookie':hex(cookie),'complement':hex(complement),
              'expected_stop':'SE_TARGET at untranslated CRT, not successful boot',
              'limitations':['OS-provider values injected identically on both sides','not complete Win32 or gameplay proof']}
    (directory/'oracle.json').write_text(json.dumps(manifest,indent=2)+'\n');print(json.dumps(manifest))


def check(directory,actual,output,live=False):
    meta=json.loads((directory/'oracle.json').read_text());errors=[];n=0
    if live:
        with actual.open('rb')as result,(directory/'input.bin').open('rb')as inputs:
            while True:
                record=result.read(SIZE)
                if not record:break
                if len(record)!=SIZE:errors.append({'case':n,'reason':'truncated'});break
                initial=inputs.read(40)
                if len(initial)!=40:errors.append({'case':n,'reason':'extra case'});break
                head=struct.unpack_from('<22Q',record);cookie,complement=head[20:]
                if head[0]!=3 or head[1]!=int(meta['crt_boundary'],16)or complement!=cookie^((1<<64)-1):
                    errors.append({'case':n,'reason':'startup boundary/cookie invariant'})
                n+=1
        passed=n==meta['cases']and n>0 and not errors
        data=dict(meta,passed=passed,compared=n,failures=errors,
                  provider='actual POSIX realtime/monotonic/process/thread services',
                  comparison='boundary and cookie/complement invariant; not exact clock-value oracle',
                  limitations=['actual clock/ID values are not compared bit-exactly with an original Windows run',
                               'stops at untranslated CRT; not complete Win32 or gameplay proof'],
                  actual_sha256=hashlib.sha256(actual.read_bytes()).hexdigest())
        output.write_text(json.dumps(data,indent=2)+'\n');print(json.dumps(data))
        if not passed:raise SystemExit(1)
        return
    with (directory/'expected.bin').open('rb')as expected,actual.open('rb')as got:
        while True:
            e=expected.read(SIZE)
            if not e:break
            a=got.read(SIZE)
            if len(a)!=SIZE:errors.append({'case':n,'reason':'truncated'});break
            eh=struct.unpack_from('<22Q',e);ah=struct.unpack_from('<22Q',a)
            if ah[:2]!=eh[:2]or ((ah[2]^eh[2])&(ah[3]&ARITH))or ah[4:]!=eh[4:]or a[176:]!=e[176:]:
                if len(errors)<10:errors.append({'case':n,'expected':[hex(v)for v in eh],'actual':[hex(v)for v in ah]})
            n+=1
        if got.read(1):errors.append({'reason':'extra output'})
    passed=n==meta['cases']and n>0 and not errors
    result=dict(meta,passed=passed,compared=n,failures=errors,actual_sha256=hashlib.sha256(actual.read_bytes()).hexdigest())
    output.write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result))
    if not passed:raise SystemExit(1)


def main():
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=1024)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True);a.add_argument('--live',action='store_true')
    a=p.parse_args()
    if a.mode=='prepare':prepare(a.exe,a.directory,a.cases)
    else:check(a.directory,a.actual,a.output,a.live)


if __name__=='__main__':main()
