#!/usr/bin/env python3
"""Isolated actual SE64 manager with independent wait/resume/ExitThread fixture.

No donor code, no original game bytes checked in. Resumed native workers are
contract callbacks; this is not original callback9520/full startup coverage.
"""
import argparse,json,struct,hashlib,shutil
from pathlib import Path
from unicorn import Uc,UC_ARCH_X86,UC_MODE_64,UC_HOOK_CODE,x86_const as ux
from capstone import x86
from pe64 import Image
from lift import Function,constant
MANAGER=0x140d029e0;OBJECT=0x1432724c0;STACK=0x600000000
REGS=[getattr(ux,'UC_X86_REG_'+n.upper())for n in('rax','rcx','rdx','rbx','rsp','rbp','rsi','rdi','r8','r9','r10','r11','r12','r13','r14','r15')]
def prepare(exe,out):
 out.mkdir(parents=True,exist_ok=True);im=Image(exe);functions=[Function(im,a,None,max_instructions=512,allow_calls=True,allow_indirect_calls=True)for a in(MANAGER,0x140d02aa0,0x140d029a0)]
 names=('WaitForSingleObject','ResumeThread','ExitThread');thunks={n:0x7001000000+16*i for i,n in enumerate(names)};image=bytearray(im.data)
 for dll in im.imports():
  for s in dll['symbols']:
   if s['name']in thunks:struct.pack_into('<Q',image,int(s['iat'],16)-im.base,thunks[s['name']])
 (out/'image.bin').write_bytes(image)
 code='#include "runtime.h"\n'+'\n'.join(f'int {f.name}(SeCpu*);'for f in functions)+'\n'+'\n'.join(f.emit()for f in functions)+'\n';(out/'translated.c').write_text(code)
 driver=Path(__file__).with_name('thread_manager_driver.c').read_text().replace('/* SERVICES */','\n'.join(f'#define {macro} {constant(thunks[n])}'for macro,n in zip(('WAIT','RESUME','EXIT'),names))).replace('/* DISPATCH */','\n'.join(f'case {constant(f.address)}:return {f.name}(c);'for f in functions));(out/'driver.c').write_text(driver)
 for src in Path(__file__).parent.glob('*.h'):shutil.copy2(src,out/src.name)
 expected=bytearray();original=set();hits=set()
 for delayed in range(2):
  for count in range(7):
   u=Uc(UC_ARCH_X86,UC_MODE_64);u.mem_map(im.base,(len(image)+4095)&~4095);u.mem_write(im.base,bytes(image));u.mem_map(STACK,0x7000);u.mem_map(0x7001000000,4096)
   block=bytearray(256);struct.pack_into('<Q',block,0x10,0x7300000000);struct.pack_into('<I',block,0x18,1);struct.pack_into('<I',block,0x2c,count)
   for i in range(count):struct.pack_into('<Q',block,0x30+i*8,0x7500000000+16*i)
   u.mem_write(OBJECT,bytes(block));u.mem_write(STACK+4096-40,struct.pack('<Q',0x7fffffff10)+bytes(32));teb=bytearray(4096)
   for off,value in((0,(1<<64)-1),(8,STACK+4096),(16,STACK),(0x30,STACK+0x2000),(0x40,0x1234),(0x48,0x10000+4*count),(0x58,STACK+0x5000)):struct.pack_into('<Q',teb,off,value)
   u.mem_write(STACK+0x2000,bytes(teb));u.mem_write(STACK+0x4000,bytes(i*7+1 for i in range(16))+bytes(112));u.mem_write(STACK+0x5000,struct.pack('<Q',STACK+0x4000)+bytes(8));u.reg_write(ux.UC_X86_REG_GS_BASE,STACK+0x2000);u.reg_write(ux.UC_X86_REG_RSP,STACK+4096-40);u.reg_write(ux.UC_X86_REG_RCX,OBJECT);u.reg_write(ux.UC_X86_REG_EFLAGS,2);u.reg_write(ux.UC_X86_REG_MXCSR,0x1f80)
   resumed=set();event=[True];exited=[]
   def hook(uc,pc,size,data):
    if pc not in thunks.values():original.add(pc);return
    hits.add(pc)
    if pc==thunks['ExitThread']:exited.append(uc.reg_read(ux.UC_X86_REG_RCX)&0xffffffff);uc.emu_stop();return
    if pc==thunks['WaitForSingleObject']:
     assert uc.reg_read(ux.UC_X86_REG_RCX)==0x7300000000 and uc.reg_read(ux.UC_X86_REG_RDX)&0xffffffff==0xffffffff and event[0];event[0]=False;result=0
    else:
     h=uc.reg_read(ux.UC_X86_REG_RCX);i=(h-0x7500000000)//16;assert h==0x7500000000+16*i and 0<=i<count and i not in resumed;resumed.add(i);result=1
    rsp=uc.reg_read(ux.UC_X86_REG_RSP);uc.reg_write(ux.UC_X86_REG_RAX,result);uc.reg_write(ux.UC_X86_REG_RIP,struct.unpack('<Q',uc.mem_read(rsp,8))[0]);uc.reg_write(ux.UC_X86_REG_RSP,rsp+8)
   u.hook_add(UC_HOOK_CODE,hook);u.emu_start(MANAGER,0,count=4096);assert exited==[0]and resumed==set(range(count))and not event[0]
   expected+=struct.pack('<16Q',*(u.reg_read(r)for r in REGS))+b''.join(u.reg_read(ux.UC_X86_REG_XMM0+i).to_bytes(16,'little')for i in range(16))
   expected+=struct.pack('<QQIIIQ',u.reg_read(ux.UC_X86_REG_EFLAGS)&(2261&~16),u.reg_read(ux.UC_X86_REG_RIP),u.reg_read(ux.UC_X86_REG_MXCSR),0,0,STACK+0x2000)
   for address,n in((STACK,4096),(STACK+0x2000,4096),(STACK+0x4000,128),(STACK+0x5000,16),(OBJECT,256)):expected+=u.mem_read(address,n)
   state=[1,0x7300000000,1]+[0]*126;expected+=struct.pack('<129Q',*state)
 (out/'expected.bin').write_bytes(expected);metadata={'scope':'isolated actual original manager, not original worker bodies or full startup','input_sha256':im.sha256,'original_roots':list(map(hex,(MANAGER,0x140d02aa0,0x140d029a0))),'cases':14,'worker_counts':list(range(7)),'event_profiles':['initial signal','real native blocked manager then main SetEvent; oracle models successful wait after wake'],'executed_original_instruction_addresses':len(original),'service_contracts':names,'volatile_registers':'private independent service convention, not original DLL clobber oracle','record_bytes_total':len(expected),'expected_sha256':hashlib.sha256(expected).hexdigest(),'state_compared':['all GPRs/XMM,defined arithmetic flags,RIP,MXCSR,LastError,exitcode,GS','whole private stack/TEB/TLS/vector','whole shared original-layout object','whole logical event table'],'limitations':['resumed workers are native contract callbacks, not original worker functions','not callback9520 or full original entry','single guest writer fixture; not general x86 memory ordering','no thread detach TLS callbacks/SEH/CRT cleanup']};(out/'oracle.json').write_text(json.dumps(metadata,indent=2)+'\n');print(json.dumps(metadata))
def check(directory,actual,output):
 expected=(directory/'expected.bin').read_bytes();data=actual.read_bytes();result={'passed':data==expected,'actual_sha256':hashlib.sha256(data).hexdigest(),'expected_sha256':hashlib.sha256(expected).hexdigest(),'first_difference':next((i for i,(a,b)in enumerate(zip(expected,data))if a!=b),None),'actual_bytes':len(data),'expected_bytes':len(expected),'oracle':json.loads((directory/'oracle.json').read_text())};output.write_text(json.dumps(result,indent=2)+'\n');print(json.dumps({k:result[k]for k in('passed','actual_sha256','first_difference')}));assert result['passed']
if __name__=='__main__':
 p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True);a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True);a=p.parse_args()
 if a.mode=='prepare':prepare(a.exe,a.directory)
 else:check(a.directory,a.actual,a.output)
