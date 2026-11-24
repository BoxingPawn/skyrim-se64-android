"""Run the pinned GOG XAudio2_7 reverb under Unicorn, writing private rows.

The single-thread platform profile models allocation, byte-memory imports and
uncontended synchronization; native libm answers imported math. This is an
instruction/DSP oracle, not an original concurrent-Windows or msvcrt oracle.
Generated snapshots and original bytes are never written into the Git tree.
"""
import sys, struct, json, hashlib, bisect, math, ctypes, os
from pathlib import Path
from pe64 import Image
from unicorn import *
from unicorn.x86_const import *

PRIVATE = Path(sys.argv[1] if len(sys.argv) > 1 else os.environ.get('SE64_PRIVATE_OUT', '/work/reverb')).resolve()
if PRIVATE.is_relative_to(Path(__file__).resolve().parent):
    raise ValueError('oracle outputs must remain private')
im=Image(PRIVATE/'XAudio2_7.dll')
assert im.sha256=='f8636ccc37bbfc84107992b60e4226eb7237417112267ed64b08f72983ac4314'
BASE=im.base; STACK=0x10000000; DATA=0x20000000; HEAP=0x40000000; RET=0x30000000; IMPORT=0x7100000000
image=bytearray(im.data); image+=bytes(im.pe.OPTIONAL_HEADER.SizeOfImage-len(image))
imports={}; slots={}
pending_indirect=False
for d in im.pe.DIRECTORY_ENTRY_IMPORT:
 for i in d.imports:
  target=IMPORT+16*len(imports);name=i.name.decode() if i.name else '#'+str(i.ordinal)
  struct.pack_into('<Q',image,i.address-BASE,target);imports[target]=name;slots[name]=target
u=Uc(UC_ARCH_X86,UC_MODE_64)
u.mem_map(BASE,len(image));u.mem_write(BASE,bytes(image))
for a,n in ((STACK,0x10000),(DATA,0x10000),(HEAP,0x800000),(RET,0x1000),(IMPORT,0x10000)):
 u.mem_map(a,n)
u.mem_write(RET,b'\xf4')
bump=0;allocs={};calls=[];functions=set();starts=sorted(a for a,b,c in im.unwind_ranges());startset=set(starts);last=[];importcalls=[]
libm=ctypes.CDLL('libm.so.6')
for n in ('sqrtf','powf','atanf','cosf','sinf','floorf'):
 f=getattr(libm,n);f.restype=ctypes.c_float;f.argtypes=[ctypes.c_float]*(2 if n=='powf' else 1)
for n in ('pow','log','cos','sin','exp'):
 f=getattr(libm,n);f.restype=ctypes.c_double;f.argtypes=[ctypes.c_double]*(2 if n=='pow' else 1)
def q(a):return struct.unpack('<Q',u.mem_read(a,8))[0]
def putq(a,v):u.mem_write(a,struct.pack('<Q',v))
def args():
 return [u.reg_read(r) for r in (UC_X86_REG_RCX,UC_X86_REG_RDX,UC_X86_REG_R8,UC_X86_REG_R9)]+[q(u.reg_read(UC_X86_REG_RSP)+0x28+8*i) for i in range(3)]
def alloc(n,align=16,zero=False):
 global bump
 bump=(bump+align-1)&-align;p=HEAP+bump;bump+=max(n,1)
 assert bump<0x800000,(n,bump)
 allocs[p]=n
 if not zero:u.mem_write(p,b'\xcc'*n)
 return p
def hook(uc,a,size,_):
 global bump,pending_indirect
 if pending_indirect and im.executable(a):functions.add(a)
 pending_indirect=False
 if im.executable(a):
  raw=bytes(u.mem_read(a,size))
  if raw[0] in (0xff,0xe8,0xe9,0xeb) or (len(raw)>1 and raw[0] in (0x48,0x41,0x49) and raw[1]==0xff):
   ins=im.decode(a)
   if ins.mnemonic=='call' or (ins.mnemonic=='jmp' and not ins.op_str.startswith('0x')):pending_indirect=True
 if a in startset:functions.add(a)
 if a not in imports:return
 name=imports[a];aa=args();x,y,z=aa[:3];result=0
 importcalls.append({'name':name,'args':aa,'xmm_in':[u.reg_read(r)&0xffffffffffffffff for r in (UC_X86_REG_XMM0,UC_X86_REG_XMM1)]})
 if name in ('malloc','CoTaskMemAlloc'):result=alloc(x)
 elif name=='_aligned_malloc':result=alloc(x,y)
 elif name in ('GetProcessHeap','HeapCreate'):result=0x12340000
 elif name=='HeapDestroy':result=1
 elif name=='HeapAlloc':result=alloc(z,16,bool(y&8))
 elif name=='InitializeCriticalSection':u.mem_write(x,bytes(40));u.mem_write(x+8,struct.pack('<i',-1))
 elif name in ('EnterCriticalSection','LeaveCriticalSection','DeleteCriticalSection'):pass
 elif name=='TryEnterCriticalSection':result=1
 elif name in ('free','_aligned_free','CoTaskMemFree','HeapFree'):
  ptr=z if name=='HeapFree' else x
  if ptr:assert ptr in allocs,(name,hex(ptr))
  result=1 if name=='HeapFree' else 0
 elif name in ('memcpy','memmove'):u.mem_write(x,bytes(u.mem_read(y,z)));result=x
 elif name=='memset':u.mem_write(x,bytes([y&255])*z);result=x
 elif name=='memcmp':
  one=bytes(u.mem_read(x,z));two=bytes(u.mem_read(y,z));result=(one>two)-(one<two)
 elif name in ('sqrtf','powf','atanf','cosf','sinf','floorf','pow','log','cos','sin','exp'):
  single=name.endswith('f');fmt='<f' if single else '<d';nn=4 if single else 8
  ins=[]
  for reg in (UC_X86_REG_XMM0,UC_X86_REG_XMM1):ins.append(struct.unpack(fmt,u.reg_read(reg).to_bytes(16,'little')[:nn])[0])
  val=getattr(libm,name)(*ins[:2 if name in ('pow','powf') else 1]);raw=struct.pack(fmt,val)
  old=u.reg_read(UC_X86_REG_XMM0).to_bytes(16,'little');u.reg_write(UC_X86_REG_XMM0,int.from_bytes(raw+old[nn:],'little'))
  importcalls[-1]['math_in']=[hex(u.reg_read(reg)) for reg in (UC_X86_REG_XMM0,UC_X86_REG_XMM1)];importcalls[-1]['math_result']=raw.hex()
 else:raise RuntimeError(('unhandled import',name,[hex(v) for v in aa],hex(q(u.reg_read(UC_X86_REG_RSP)))))
 importcalls[-1]['result']=result&0xffffffffffffffff
 importcalls[-1]['xmm_out']=u.reg_read(UC_X86_REG_XMM0)&0xffffffffffffffff
 u.reg_write(UC_X86_REG_RAX,result&0xffffffffffffffff)
 sp=u.reg_read(UC_X86_REG_RSP);u.reg_write(UC_X86_REG_RIP,q(sp));u.reg_write(UC_X86_REG_RSP,sp+8)
u.hook_add(UC_HOOK_CODE,hook)
def bad(uc,access,a,size,value,_):
 print('BAD MEMORY',access,hex(a),size,'rip',hex(u.reg_read(UC_X86_REG_RIP)),file=sys.stderr);return False
u.hook_add(UC_HOOK_MEM_INVALID,bad)
def call(addr,aa=(),label=''):
 sp=STACK+0x7ff8;putq(sp,RET)
 for r,v in zip((UC_X86_REG_RCX,UC_X86_REG_RDX,UC_X86_REG_R8,UC_X86_REG_R9),aa):u.reg_write(r,v)
 for i,v in enumerate(aa[4:]):putq(sp+0x28+8*i,v)
 u.reg_write(UC_X86_REG_RSP,sp);u.reg_write(UC_X86_REG_EFLAGS,2);u.reg_write(UC_X86_REG_MXCSR,0x1f80)
 functions.add(addr)
 before=[bytes(u.mem_read(a,n)) for a,n in ((BASE,len(image)),(STACK,0x10000),(DATA,0x10000),(HEAP,0x800000))]
 regs=[UC_X86_REG_RAX,UC_X86_REG_RCX,UC_X86_REG_RDX,UC_X86_REG_RBX,UC_X86_REG_RSP,UC_X86_REG_RBP,UC_X86_REG_RSI,UC_X86_REG_RDI]+list(range(UC_X86_REG_R8,UC_X86_REG_R15+1))
 inregs=[u.reg_read(r) for r in regs];inxmm=b''.join(u.reg_read(UC_X86_REG_XMM0+i).to_bytes(16,'little') for i in range(16));inflags=u.reg_read(UC_X86_REG_EFLAGS);inmxcsr=u.reg_read(UC_X86_REG_MXCSR);bump_before=bump;first_import=len(importcalls)
 try:u.emu_start(addr,RET,count=10000000)
 finally:
  (PRIVATE/'executed-functions.json').write_text(json.dumps([hex(x) for x in sorted(functions)],indent=2))
  (PRIVATE/'imports-seen.json').write_text(json.dumps(importcalls,indent=2))
 assert u.reg_read(UC_X86_REG_RIP)==RET,hex(u.reg_read(UC_X86_REG_RIP))
 result=u.reg_read(UC_X86_REG_RAX);print(label,hex(addr),'->',hex(result),'heap',bump,flush=True)
 after=[bytes(u.mem_read(a,n)) for a,n in ((BASE,len(image)),(STACK,0x10000),(DATA,0x10000),(HEAP,bump))]
 outregs=[u.reg_read(r) for r in regs];outxmm=b''.join(u.reg_read(UC_X86_REG_XMM0+i).to_bytes(16,'little') for i in range(16))
 trace=importcalls[first_import:]
 row=struct.pack('<4Q',addr,bump_before,bump,len(trace))+struct.pack('<32Q',*(inregs+outregs))+inxmm+outxmm+struct.pack('<QQII',inflags,u.reg_read(UC_X86_REG_EFLAGS),inmxcsr,u.reg_read(UC_X86_REG_MXCSR))
 for t in trace:row+=struct.pack('<32s8Q',t['name'].encode(),*t['args'][:4],*t['xmm_in'],t['xmm_out'],t['result'])
 for old,new in zip(before,after):row+=old[:len(new)]+new
 (PRIVATE/('case%03d.bin'%len(calls))).write_bytes(row)
 calls.append({'label':label,'target':hex(addr),'args':[hex(x) for x in aa],'rax':hex(result)})
 return result
def method(obj,slot,aa=(),label=''):
 return call(q(q(obj)+slot*8),(obj,*aa),label)
def run():
 u.mem_write(DATA,bytes.fromhex('0e13936a531dd141a9cfe758800bb179'))
 u.mem_write(DATA+0x20,bytes.fromhex('0100000000000000c000000000000046'))
 u.mem_write(DATA+0x40,bytes.fromhex('0000000000000000c000000000000046'))
 assert call(0x18002e1b4,(DATA,DATA+0x20,DATA+0x80),'DllGetClassObject')==0
 factory=q(DATA+0x80)
 assert method(factory,3,(0,DATA+0x40,DATA+0x88),'CreateInstance')==0
 obj=q(DATA+0x88);print('OBJECT',hex(obj),'VTABLE',hex(q(obj)),[hex(q(q(obj)+8*i)) for i in range(13)],flush=True)
 method(factory,2,label='factory Release')
 method(obj,3,(DATA+0x90,),label='GetRegistrationProperties')
 method(obj,6,(0,0),label='Initialize')
 u.mem_write(DATA+0x60,bytes.fromhex('01c00ba997e897e855e49e4700000001'))
 assert method(obj,0,(DATA+0x60,DATA+0x98),label='QI IXAPOParameters27')==0
 params=q(DATA+0x98)

 fmt=struct.pack('<HHIIHHH',3,2,48000,48000*8,8,32,0)
 u.mem_write(DATA+0x100,fmt);u.mem_write(DATA+0x200,struct.pack('<QI',DATA+0x100,512))
 assert method(obj,8,(1,DATA+0x200,1,DATA+0x200),label='LockForProcess')==0
 method(params,4,(DATA+0x500,52),label='GetParameters locked')
 print('locked parameters',bytes(u.mem_read(DATA+0x500,52)).hex(),flush=True)
 method(params,3,(DATA+0x500,52),label='SetParameters locked')
 u.mem_write(DATA+0x1000,struct.pack('<1024f',*([1.,-0.5]+[0.]*1022)))
 u.mem_write(DATA+0x300,struct.pack('<QII',DATA+0x1000,1,512));u.mem_write(DATA+0x320,struct.pack('<QII',DATA+0x3000,1,512))
 for block in range(12):
  method(obj,10,(1,DATA+0x300,1,DATA+0x320,1),label='Process impulse %d'%block)
  u.mem_write(DATA+0x1000,bytes(4096))
  pcm=bytes(u.mem_read(DATA+0x3000,4096));print('nonzero',sum(b!=0 for b in pcm),flush=True)
 print('out first',struct.unpack('<16f',u.mem_read(DATA+0x3000,64)))
 method(obj,11,(123,),label='CalcInputFrames');method(obj,12,(456,),label='CalcOutputFrames')
 method(obj,7,label='Reset')
 method(obj,9,label='UnlockForProcess');method(params,2,label='params Release');method(obj,2,label='Release')
 (PRIVATE/'calls.json').write_text(json.dumps(calls,indent=2))
 (PRIVATE/'mapped-image.bin').write_bytes(bytes(image))
 (PRIVATE/'iat.bin').write_bytes(b''.join(struct.pack('<Q32s',a,n.encode()) for a,n in imports.items()))
 (PRIVATE/'iat.json').write_text(json.dumps({hex(k):v for k,v in imports.items()},indent=2))
if __name__=='__main__':
 for old in PRIVATE.glob('case[0-9][0-9][0-9].bin'):old.unlink()
 run()
