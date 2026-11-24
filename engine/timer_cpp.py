#!/usr/bin/env python3
"""Original callback prefix with hardware-validated rational FP status fixtures.

Original instructions execute without replacement. Unicorn result bits must
agree with an independent rational fixture; only the exact missing status bits
are supplied. Every observation additionally needs native x86 validation.
"""
import argparse,json,struct,math
from fractions import Fraction
from pathlib import Path
from capstone import x86
from unicorn import x86_const as ux
import fp_cpp as previous
import cpp_pages,cpp_batch
import heap_complete_prefix as vm
from lift import constant
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('fp_softfloat.c',)
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION=previous.FRONTIER_DESCRIPTION
prepare_image=previous.prepare_image
driver_extra=previous.driver_extra
OBSERVATIONS=[]
ORIGINAL_FP_PCS=set()
MEMMOVES=[]
OPS={'cvtsi2ss','cvtsi2sd','mulss','divsd','cvtps2pd','cvttsd2si','cvttss2si','mulps','subps','addps','cvtps2dq','sqrtss','subss','addss','cvtdq2ps','comiss'}
def extend(im,functions):
 global BOUNDARY
 result=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return result
def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-timer-fp.bin').write_bytes(b''.join(struct.pack('<IIQQQII',*r)for r in OBSERVATIONS))
 (directory/'original-timer-fp.json').write_text(json.dumps({'scope':'rational result/status fixture, requires independent native x86 confirmation','observations':len(OBSERVATIONS),'operation_ids':sorted({r[0]for r in OBSERVATIONS}),'original_instruction_addresses':list(map(hex,sorted(ORIGINAL_FP_PCS))),'memmove_calls':MEMMOVES},indent=2)+'\n')
def fraction(bits,width):
 exponent=(bits>>(23 if width==32 else 52))&((1<<(8 if width==32 else 11))-1)
 magnitude=bits&((1<<(width-1))-1)
 if magnitude and(exponent==0 or exponent==(255 if width==32 else 2047)):raise AssertionError('original non-normal FP input needs implementation')
 return Fraction(struct.unpack('<f'if width==32 else'<d',bits.to_bytes(width//8,'little'))[0])
def rounded(value,width,control,zero_sign=0):
 negative=value<0 or(value==0 and zero_sign);sign=int(negative)<<(width-1);value=abs(value)
 if not value:return sign,control
 near=int.from_bytes(struct.pack('<f'if width==32 else'<d',float(value)),'little')
 minimum,maximum=(0x800000,0x7f800000)if width==32 else(0x10000000000000,0x7ff0000000000000)
 if not minimum<near<maximum-1:raise AssertionError('original boundary-result FP needs implementation')
 options=[(bits,fraction(bits,width))for bits in range(near-1,near+2)];mode=(control>>13)&3
 if mode==0:choice=min(options,key=lambda p:(abs(p[1]-value),p[0]&1))
 elif(mode==1 and negative)or(mode==2 and not negative):choice=min((p for p in options if p[1]>=value),key=lambda p:p[1])
 else:choice=max((p for p in options if p[1]<=value),key=lambda p:p[1])
 return choice[0]|sign,control|(0x20 if choice[1]!=value else 0)
def scalar(op,a,b,control):
 if control&0xffff8040 or control&0x1f80!=0x1f80:raise AssertionError('original FP control requires implementation')
 if op in(0,1):return rounded(Fraction(a-(1<<64)if a>>63 else a),32 if op==0 else 64,control)
 if op==2:return rounded(fraction(a,32)*fraction(b,32),32,control,(a^b)>>31)
 if op==9:
  aa,bb=a&0x7fffffff,b&0x7fffffff
  if(aa and aa<0x800000)or(bb and bb<0x800000):raise AssertionError('original COMISS denormal requires implementation')
  if aa>0x7f800000 or bb>0x7f800000:return 0x45,control|1
  left,right=struct.unpack('<f',a.to_bytes(4,'little'))[0],struct.unpack('<f',b.to_bytes(4,'little'))[0]
  return 0x40 if left==right else 1 if left<right else 0,control
 if op==8:
  integer=a&0xffffffff
  if integer>>31:integer-=1<<32
  return rounded(Fraction(integer),32,control)
 if op==12:
  value=fraction(a,32)
  if not value:return a&0x80000000,control
  if value<0:raise AssertionError('original negative SQRT needs additional domain support')
  near=int.from_bytes(struct.pack('<f',math.sqrt(float(value))),'little')
  candidates=[(bits,fraction(bits,32))for bits in range(near-2,near+3)]
  low=max((p for p in candidates if p[1]*p[1]<=value),key=lambda p:p[1]);high=min((p for p in candidates if p[1]*p[1]>=value),key=lambda p:p[1]);mode=(control>>13)&3
  if low[0]==high[0]:return low[0],control
  if mode==0:
   midpoint=(low[1]+high[1])**2;target=4*value
   selected=low if target<midpoint or(target==midpoint and not low[0]&1)else high
  else:selected=high if mode==2 else low
  return selected[0],control|0x20
 if op==13:
  value=fraction(a,32);integer=int(value)
  if not -(1<<63)<=integer<(1<<63):return 1<<63,control|1
  return integer&((1<<64)-1),control|(0x20 if Fraction(integer)!=value else 0)
 if op==11:
  value=fraction(a,32);mode=(control>>13)&3
  integer=round(value)if mode==0 else value.numerator//value.denominator if mode==1 else-((-value.numerator)//value.denominator)if mode==2 else int(value)
  if not -(1<<31)<=integer<(1<<31):return 1<<31,control|1
  return integer&0xffffffff,control|(0x20 if Fraction(integer)!=value else 0)
 if op==10:return scalar(7,a,b^0x80000000,control)
 if op==7:
  left,right=fraction(a,32),fraction(b,32);value=left+right
  both_zero=not left and not right
  zero_sign=(a>>31)if both_zero and(a^b)&0x80000000==0 else int(((control>>13)&3)==1)
  return rounded(value,32,control,zero_sign)
 if op==3:return rounded(fraction(a,64)/fraction(b,64),64,control,(a^b)>>63)
 if op==4:return rounded(fraction(a,32),64,control,a>>31)
 if op in(5,6):
  bits=64 if op==5 else 32;value=fraction(a,bits);integer=int(value)
  if not -(1<<(bits-1))<=integer<(1<<(bits-1)):return 1<<(bits-1),control|1
  return integer&((1<<bits)-1),control|(0x20 if Fraction(integer)!=value else 0)
 raise AssertionError('unknown FP fixture operation')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global OBSERVATIONS,ORIGINAL_FP_PCS,MEMMOVES
  OBSERVATIONS=[];ORIGINAL_FP_PCS=set();MEMMOVES=[];super().__init__(im,uc,bindings,functions)
  self.fp_instructions={i.address:i for f in functions for i in f.instructions.values()if i.mnemonic in OPS};self.fp_pending=None;self.memmove_imports={int(b['thunk'],16)for b in bindings if b['name']=='memmove'}
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return se_crt_import(c,&crt,SE_CRT_MEMMOVE);'for a in self.memmove_imports]
 def setup(self):
  super().setup();self.fp_pending=None
 def operand(self,ins,o,bits):
  if o.type==x86.X86_OP_REG:value=self.uc.reg_read(getattr(ux,'UC_X86_REG_'+ins.reg_name(o.reg).upper()))
  elif o.type==x86.X86_OP_MEM:
   m=o.mem
   def reg(r):return 0 if not r else ins.address+ins.size if r==x86.X86_REG_RIP else self.uc.reg_read(getattr(ux,'UC_X86_REG_'+ins.reg_name(r).upper()))
   segment=0
   if m.segment:
    if m.segment!=x86.X86_REG_GS:raise AssertionError('unsupported FP operand segment')
    segment=self.uc.reg_read(ux.UC_X86_REG_GS_BASE)
   value=self.read((reg(m.base)+reg(m.index)*m.scale+m.disp+segment)&((1<<64)-1),bits//8)
  else:raise AssertionError('unsupported original FP operand')
  return value&((1<<bits)-1)
 def finish_fp(self):
  if self.fp_pending is None:return
  register,bits,result,before,after=self.fp_pending
  actual=(self.uc.reg_read(ux.UC_X86_REG_RFLAGS)&0x8d5)if register is None else self.uc.reg_read(register)&((1<<bits)-1)
  if actual!=result:raise AssertionError('original FP result/flags disagree with independent fixture')
  observed=self.uc.reg_read(ux.UC_X86_REG_MXCSR)
  if observed not in(before,after):raise AssertionError('unrecognized original FP status discrepancy')
  self.uc.reg_write(ux.UC_X86_REG_MXCSR,after);self.fp_pending=None
 def event(self,op,a,b,before):
  result,after=scalar(op,a,b,before);OBSERVATIONS.append((op,before,a,b,result,after,0));return result,after
 def move_span(self,address,size,write=False):
  if vm.VM<=address<vm.VM+vm.VM_SIZE:self.check_vm(address,size);return
  if self.image_base<=address and address+size<=self.image_base+len(self.pristine):
   if write:self.static_write(self.uc,0,address,size,0,None)
   return
  known=((0x300000000,0x300004000),(0x400000000,0x400001000),(BASE,BASE+SIZE))+self.additional_memory
  if not any(lo<=address and size<=hi-lo and address-lo<=hi-lo-size for lo,hi in known):raise AssertionError(f'unserialized original memmove span {address:#x}+{size:#x}')
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address in self.memmove_imports:
   u=self.uc;destination,source,length=[u.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8)]
   if length:
    self.move_span(source,length);self.move_span(destination,length,True);snapshot=bytes(u.mem_read(source,length));u.mem_write(destination,snapshot)
   MEMMOVES.append({'destination':hex(destination),'source':hex(source),'bytes':length,'overlap':bool(length and source<destination+length and destination<source+length)})
   self.service_hits.add('memmove');self.ret(destination);return True
  if address in self.fp_instructions:
   ORIGINAL_FP_PCS.add(address)
   ins=self.fp_instructions[address];n=ins.mnemonic;ops=ins.operands;before=self.uc.reg_read(ux.UC_X86_REG_MXCSR);register=getattr(ux,'UC_X86_REG_'+ins.reg_name(ops[0].reg).upper())
   if n=='comiss':
    result,after=self.event(9,self.operand(ins,ops[0],32),self.operand(ins,ops[1],32),before);bits=64;register=None
   elif n in('cvtsi2ss','cvtsi2sd'):
    bits=32 if n=='cvtsi2ss'else 64;result,after=self.event(0 if bits==32 else 1,self.operand(ins,ops[1],64),0,before)
   elif n in('cvtdq2ps','cvtps2dq'):
    source=self.operand(ins,ops[1],128);result=0;after=before;bits=128
    for lane in range(4):
     value,after=self.event(11 if n=='cvtps2dq'else 8,(source>>(lane*32))&0xffffffff,0,after);result|=value<<(lane*32)
   elif n in('mulps','subps','addps'):
    left=self.operand(ins,ops[0],128);right=self.operand(ins,ops[1],128);result=0;after=before;bits=128
    for lane in range(4):
     value,after=self.event(10 if n=='subps'else 7 if n=='addps'else 2,(left>>(lane*32))&0xffffffff,(right>>(lane*32))&0xffffffff,after);result|=value<<(lane*32)
   elif n in('mulss','divsd','addss','subss','sqrtss'):
    bits=64 if n=='divsd'else 32;operation=3 if n=='divsd'else 7 if n=='addss'else 10 if n=='subss'else 12 if n=='sqrtss'else 2;result,after=self.event(operation,self.operand(ins,ops[1],bits)if n=='sqrtss'else self.operand(ins,ops[0],bits),0 if n=='sqrtss'else self.operand(ins,ops[1],bits),before)
   elif n=='cvtps2pd':
    source=self.operand(ins,ops[1],64);low,intermediate=self.event(4,source&0xffffffff,0,before);high,after=self.event(4,source>>32,0,intermediate);bits=128;result=low|(high<<64)
   else:
    bits=ops[0].size*8;source_bits=64 if n=='cvttsd2si'else 32;result,after=self.event(5 if n=='cvttsd2si'else 13 if bits==64 else 6,self.operand(ins,ops[1],source_bits),0,before)
   self.fp_pending=(register,bits,result,before,after)
  return super().hook(address)
 def tail(self):
  self.finish_fp();return super().tail()
def validate_hardware(directory):
 data=(directory/'original-timer-fp.bin').read_bytes()
 if len(data)%40:raise AssertionError('invalid FP observations')
 if not data:return {'required':False,'observations':0}
 fingerprint=14695981039346656037
 for byte in data:fingerprint=((fingerprint^byte)*1099511628211)&((1<<64)-1)
 result=json.loads((directory/'native-timer-fp-hardware.json').read_text())
 if not result.get('passed')or result.get('original_FP_observations_checked_on_x86')!=len(data)//40 or result.get('input_fnv1a64')!=f'{fingerprint:016x}':raise AssertionError('missing/stale actual x86 FP observation validation')
 return result
if __name__=='__main__':
 from crt_prefix import prepare,check
 p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True);a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=1);a.add_argument('--callbacks',type=int,default=6180);a.add_argument('--targets',type=Path);a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True);a=p.parse_args()
 if a.mode=='prepare':
  cpp_batch.CPP_COUNT=a.callbacks
  if a.targets:cpp_batch.OBSERVED_TARGETS=[int(v,0)for v in json.loads(a.targets.read_text())['targets']]
  prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='timer_cpp',entry_only=True)
  file=a.directory/'oracle.json';d=json.loads(file.read_text());event=json.loads((a.directory/'original-timer-fp.json').read_text());d.update(original_cpp_callbacks_selected=a.callbacks,original_cpp_callback_addresses=list(map(hex,cpp_batch.SELECTED)),original_static_page_addresses=list(map(hex,cpp_pages.STATIC_LAYOUT)),original_static_page_bytes=cpp_pages.PAGE,mxcsr_initial='0x1f80',mxcsr_final_compared=True,original_timer_fp_observations=event,oracle_status_correction='independent rational fixtures for missing Unicorn status; both DIVSS and new FP observations REQUIRE actual x86 validation');file.write_text(json.dumps(d,indent=2)+'\n')
 else:
  div_validation=previous.validate_hardware_observations(a.directory);validation=validate_hardware(a.directory)
  check(a.directory,a.actual,a.output);result=json.loads(a.output.read_text());result.update(native_x86_original_fp_validation=div_validation,native_x86_timer_fp_validation=validation);a.output.write_text(json.dumps(result,indent=2)+'\n')
