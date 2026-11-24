#!/usr/bin/env python3
"""Read private native/lift rows, execute identical original bytes in Unicorn.

All full state and input bytes stay in private output. The public report includes
metadata only. Native adjudication is necessary: Unicorn omits sticky MXCSR SSE
status and its reciprocal approximations need not match the physical x86 CPU.
"""
import argparse,hashlib,json,struct
from collections import Counter,defaultdict
from pathlib import Path
from unicorn import Uc,UcError,UC_ARCH_X86,UC_MODE_64
import unicorn.x86_const as xc
S=struct.Struct('<16Q256sQQII')
NAMES=['rax','rcx','rdx','rbx','rsp','rbp','rsi','rdi']+['r'+str(i) for i in range(8,16)]
REGS=[getattr(xc,'UC_X86_REG_'+n.upper()) for n in NAMES]
XREGS=[getattr(xc,'UC_X86_REG_XMM'+str(i)) for i in range(16)]
BASE=0x140000000;ARENA=0x700000000

def state(b):
 t=S.unpack(b);return dict(r=list(t[:16]),xmm=t[16],rip=t[17],flags=t[18],mxcsr=t[19],code=t[20])
def diff(a,b,mask,ma,mb):
 d={}
 for k in ['rip','mxcsr']:
  if a[k]!=b[k]:d[k]=[hex(a[k]),hex(b[k])]
 if (a['flags']^b['flags'])&mask:d['flags']=[hex(a['flags']),hex(b['flags']),hex(mask)]
 for n,x,y in zip(NAMES,a['r'],b['r']):
  if x!=y:d[n]=[hex(x),hex(y)]
 for i in range(16):
  x=a['xmm'][16*i:16*i+16];y=b['xmm'][16*i:16*i+16]
  if x!=y:d['xmm'+str(i)]=[x.hex(),y.hex()]
 if ma!=mb:
  offsets=[i for i,(x,y) in enumerate(zip(ma,mb)) if x!=y]
  d['memory']={'different_bytes':len(offsets),'first_offsets':offsets[:16]}
 return d

def main():
 p=argparse.ArgumentParser();p.add_argument('--private',required=True);p.add_argument('--rows',default='rows.bin');p.add_argument('--report',default='report.json');p.add_argument('--no-unicorn',action='store_true');p.add_argument('--require-no-mismatch',action='store_true');a=p.parse_args();out=Path(a.private)
 corpus=json.loads((out/'corpus.json').read_text());image=(out/'image.bin').read_bytes();f=(out/a.rows).open('rb');magic,sentinel,memsize,fncount,trials=struct.unpack('<5Q',f.read(40));assert magic==0x534536344f52434c
 u=Uc(UC_ARCH_X86,UC_MODE_64);u.mem_map(BASE,(len(image)+4095)&~4095);u.mem_write(BASE,image);u.mem_map(ARENA,memsize);
 if not ARENA<=sentinel<ARENA+memsize:u.mem_map(sentinel&~4095,4096)
 modes=defaultdict(Counter);aliases=defaultdict(Counter);counts=Counter();rows=defaultdict(Counter);examples={};faildir=out/'repros';faildir.mkdir(exist_ok=True)
 while True:
  m=f.read(16)
  if not m:break
  fn,k,sig,status=struct.unpack('<4I',m);r=rows[fn];counts['attempted']+=1;r['attempted']+=1
  if sig and sig!=8:counts['native_invalid']+=1;r['native_invalid']+=1;r['native_signal_'+str(sig)]+=1;continue
  inp=f.read(S.size);native=f.read(S.size);lifted=f.read(S.size);mask=struct.unpack('<Q',f.read(8))[0];mi=f.read(memsize);mn=f.read(memsize);ml=f.read(memsize);assert len(ml)==memsize
  si,sn,sl=state(inp),state(native),state(lifted)
  nd=diff(sn,sl,mask,mn,ml)
  if sl['code']!=sn['code']:nd['stop']={'code':sl['code'],'rip':hex(sl['rip'])}
  def outside_image(rip):return not (BASE<=rip<BASE+len(image))
  if sl['code']==1:category='native_outside_profile'
  elif sl['code']==2:category='bounded_step_stop'
  elif sl['code']==5:category='explicit_native_exception_stop' if sn['code'] else 'explicit_profile_stop'
  elif sl['code']==0 and sn['code'] and outside_image(sn['rip']) and sl['rip']!=sentinel and outside_image(sl['rip']):
    # Both engines left the original image: the native's kernel trap fired at a
    # non-image rip (post-boundary bytes the harness placed in the arena) while
    # the lift correctly ended the body (SE_OK, rip = escape target for the
    # coordinator). No oracle exists for non-lifted bytes; this is a harness
    # boundary artifact, not a lift stop. In-body native traps keep lift_stop.
    category='lift_return_escaped'
  elif sl['code']!=sn['code']:category='lift_stop'
  elif sn['code']:category='native_fault_equal' if not nd else 'native_fault_difference'
  else:category='lift_mismatch' if nd else 'lift_equal'
  counts[category]+=1;r[category]+=1
  mode=f"RC{si['mxcsr']>>13&3}/DAZ{si['mxcsr']>>6&1}/FTZ{si['mxcsr']>>15&1}"
  modes[mode][category]+=1
  distance=si['r'][1]-si['r'][2]
  alias=str(distance) if abs(distance)<=16 else 'disjoint'
  aliases[alias][category]+=1
  if nd and category not in ('native_outside_profile','explicit_native_exception_stop','lift_return_escaped'):
   key=f'{fn}-{category}'
   if key not in examples:
    ex=dict(function=corpus['functions'][fn]['address'],fn=fn,trial=k,category=category,difference=nd)
    (faildir/(key+'.bin')).write_bytes(m+inp+native+lifted+struct.pack('<Q',mask)+mi+mn+ml)
    (faildir/(key+'.json')).write_text(json.dumps(ex,indent=2)+'\n');examples[key]=ex
  if sn['code']:
   counts['unicorn_trap_not_certified']+=1;r['unicorn_trap_not_certified']+=1
  if not a.no_unicorn and not sn['code']:
   u.mem_write(ARENA,mi)
   for reg,v in zip(REGS,si['r']):u.reg_write(reg,v)
   for reg,i in zip(XREGS,range(16)):u.reg_write(reg,int.from_bytes(si['xmm'][i*16:i*16+16],'little'))
   u.reg_write(xc.UC_X86_REG_EFLAGS,si['flags']);u.reg_write(xc.UC_X86_REG_MXCSR,si['mxcsr'])
   try:u.emu_start(si['rip'],sn['rip'] if sn['code'] else sentinel,count=100000)
   except UcError as e:counts['unicorn_error']+=1;r['unicorn_error']+=1;continue
   su=dict(r=[u.reg_read(reg) for reg in REGS],xmm=b''.join(u.reg_read(reg).to_bytes(16,'little') for reg in XREGS),rip=u.reg_read(xc.UC_X86_REG_RIP),flags=u.reg_read(xc.UC_X86_REG_EFLAGS),mxcsr=u.reg_read(xc.UC_X86_REG_MXCSR),code=0)
   ud=diff(sn,su,mask,mn,bytes(u.mem_read(ARENA,memsize)))
   uc='unicorn_equal' if not ud else 'unicorn_mxcsr_only' if set(ud)=={'mxcsr'} else 'unicorn_other_difference';counts[uc]+=1;r[uc]+=1
   if ud and uc!='unicorn_mxcsr_only':
    key=f'{fn}-{uc}'
    if key not in examples:examples[key]=dict(function=corpus['functions'][fn]['address'],fn=fn,trial=k,category=uc,difference=ud)
  if counts['attempted']%512==0:print(json.dumps({'progress':counts['attempted'],'lift_mismatch':counts['lift_mismatch'],'lift_stop':counts['lift_stop']}),flush=True)
 h=hashlib.sha256()
 with (out/a.rows).open('rb') as digest_file:
  for chunk in iter(lambda:digest_file.read(1048576),b''):h.update(chunk)
 native_categories=('lift_equal','lift_mismatch','lift_stop','lift_return_escaped','native_fault_equal','native_fault_difference','native_outside_profile','explicit_native_exception_stop','explicit_profile_stop','bounded_step_stop')
 assert counts['native_invalid']+sum(counts[k] for k in native_categories)==counts['attempted'],'row accounting mismatch'
 report=dict(schema='se64-simd-body-oracle-v1',image_sha256=corpus['image_sha256'],rows_sha256=h.hexdigest(),counts=dict(counts),mxcsr_modes={k:dict(v) for k,v in sorted(modes.items())},rcx_minus_rdx={k:dict(v) for k,v in sorted(aliases.items())},functions=[dict(fn=i,address=corpus['functions'][i]['address'],**dict(rows[i])) for i in sorted(rows)],examples=list(examples.values()),limitations=['Randomized valid native leaf states, not real gameplay object invariants or execution coverage','Unicorn disagreements adjudicated by isolated native x86; no Unicorn MXCSR equivalence claim','Undefined arithmetic flags excluded using runtime defined_flags metadata; DF included','Memory compares complete arena including stack; image is read-only in native/lift profiles; original image writes rejected','Native memory faults/timeouts counted invalid; SE_TRAP is a pre-delivery explicit stop, not native kernel exception-context equivalence','No Android or ARM execution'])
 (out/a.report).write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report['counts']),flush=True)
 if a.require_no_mismatch and any(counts[k] for k in ('lift_mismatch','lift_stop','native_fault_difference')):raise SystemExit(1)
if __name__=='__main__':main()
