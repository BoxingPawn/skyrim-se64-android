"""Controlled replay of pinned retail 2.7 lifecycle branches (private DLL).

Actual DestroyVoice/Release instructions run; locks/native graph teardown are
explicit successful environment boundaries. This is not a full Windows audio,
callback scheduling, destructor, native resource, or PCM oracle.
"""
import argparse, hashlib, json, struct
from pathlib import Path
from pe64 import Image
from unicorn import Uc, UC_ARCH_X86, UC_MODE_64, UC_HOOK_CODE
from unicorn.x86_const import *

SHA='f8636ccc37bbfc84107992b60e4226eb7237417112267ed64b08f72983ac4314'
BASE=0x180000000; DATA=0x20000000; STACK=0x30000000; RET=0x50000000; STUB=0x60000000
DESTROY=BASE+0x286d4; RELEASE=BASE+0x28268

def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('dll');p.add_argument('output');a=p.parse_args()
 image=Image(a.dll);assert image.sha256==SHA
 rows=[]
 def fixture():
  u=Uc(UC_ARCH_X86,UC_MODE_64);u.mem_map(BASE,(len(image.data)+4095)&-4096);u.mem_write(BASE,image.data)
  for at,n in [(DATA,0x10000),(STACK,0x10000),(RET,4096),(STUB,4096)]:u.mem_map(at,n)
  def put(at,value,n=8):u.mem_write(at,int(value).to_bytes(n,'little'))
  def q(at):return int.from_bytes(u.mem_read(at,8),'little')
  def done(value=0):
   sp=u.reg_read(UC_X86_REG_RSP);u.reg_write(UC_X86_REG_RAX,value);u.reg_write(UC_X86_REG_RSP,sp+8);u.reg_write(UC_X86_REG_RIP,q(sp))
  def call(pc,obj):
   sp=STACK+0x8008;put(sp,RET);u.reg_write(UC_X86_REG_RSP,sp);u.reg_write(UC_X86_REG_RCX,obj);u.reg_write(UC_X86_REG_RAX,0xfeed);u.reg_write(UC_X86_REG_EFLAGS,2)
   u.emu_start(pc,RET,count=10000);assert u.reg_read(UC_X86_REG_RIP)==RET
  return u,put,q,done,call
 for kind in [1,3,4]:
  for inbound in [0,1,2,768,0x100000001]:
   u,put,q,done,call=fixture();engine=DATA;voice=DATA+0x1000;vtable=DATA+0x2000;lockvt=DATA+0x3000;native=DATA+0x4000;nativevt=DATA+0x5000
   put(voice,vtable);put(voice+0x60,engine);put(voice+0xd0,inbound);put(engine+0x40,lockvt);put(engine+0x104,77,4);put(engine+0x108,native);put(native,nativevt)
   put(lockvt+0x10,STUB);put(lockvt+0x28,STUB+0x10);put(BASE+0x1190,STUB+0x20)
   put(vtable+0xa8,STUB+0x30);put(vtable+0xa0,STUB+0x40);put(vtable+0x98,STUB+0x50);put(nativevt+0x80,STUB+0x60);put(nativevt+0x88,STUB+0x70)
   events=[]
   named={STUB:'lock',STUB+0x10:'unlock',STUB+0x20:'thread',STUB+0x30:'kind',STUB+0x40:'voice_destructor',STUB+0x50:'storage',STUB+0x60:'native_lock',STUB+0x70:'native_unlock',BASE+0x275a0:'stop_engine',BASE+0x2734c:'remove_graph',BASE+0x26504:'commit_graph',BASE+0x24948:'free'}
   def hook(uc,pc,size,unused):
    if pc not in named:return
    name=named[pc];events.append(name);done(100 if name=='thread' else kind if name=='kind' else voice if name=='storage' else 0)
   u.hook_add(UC_HOOK_CODE,hook);before=bytes(u.mem_read(DATA,0x10000));call(DESTROY,voice)
   assert bytes(u.mem_read(DATA,0x10000))==before # boundaries themselves do not mutate fixture
   if inbound:assert events==['lock','thread','unlock'],events
   else:
    expected=['lock','thread','kind']+(['stop_engine']if kind==4 else [])+['remove_graph','unlock','native_lock','voice_destructor','commit_graph','native_unlock','storage','free']
    assert events==expected,(events,expected)
   rows.append(dict(method='DestroyVoice',kind=kind,inbound=inbound,blocked=bool(inbound),events=events))
 for refs in [1,2,3,0x7fffffff]:
  u,put,q,done,call=fixture();obj=DATA+0x1000;vt=DATA+0x2000;events=[];put(obj,vt);put(obj+8,refs,4);put(vt+0x18,STUB)
  # Keep the DLL-global reference >1 to exclude unrelated DLL-global heap teardown.
  put(BASE+0x7b938,2,4)
  def hook(uc,pc,size,unused):
   if pc==STUB:events.append('engine_destructor');done(0)
   elif pc==BASE+0x24948:events.append('free');done(0)
  u.hook_add(UC_HOOK_CODE,hook);call(RELEASE,obj)
  assert u.reg_read(UC_X86_REG_RAX)==refs-1 and q(obj+8)&0xffffffff==refs-1
  assert events==(['engine_destructor','free']if refs==1 else [])
  rows.append(dict(method='Release',refs_before=refs,refs_after=refs-1,events=events))
 result=dict(passed=True,sha256=SHA,cases=len(rows),rows=rows,limitations=__doc__.strip())
 Path(a.output).write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(dict(passed=True,cases=len(rows),retail_destroy_inbound_is_void_noop=True,retail_release_returns_remaining_refcount=True)))
if __name__=='__main__':main()
