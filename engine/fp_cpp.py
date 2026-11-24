#!/usr/bin/env python3
"""Original callback prefix with explicitly initialized/compared guest MXCSR."""
import argparse,json,struct
from fractions import Fraction
from capstone import x86
from pathlib import Path
from unicorn import x86_const as ux
import compare_cpp as previous
import cpp_pages,cpp_batch
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION=previous.FRONTIER_DESCRIPTION
prepare_image=previous.prepare_image
OBSERVATIONS=[]
def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-divss-observations.bin').write_bytes(b''.join(struct.pack('<5I',*row)for row in OBSERVATIONS))
 (directory/'original-divss-observations.json').write_text(json.dumps({'scope':'independent rational-result/status oracle; MUST validate each observation on native x86 before accepting prefix proof','observations':len(OBSERVATIONS),'unique_inputs':len(set(tuple(r[:3])for r in OBSERVATIONS))},indent=2)+'\n')
def normal_division(a,b,control):
 aa,bb=a&0x7fffffff,b&0x7fffffff
 if not 0x800000<=bb<0x7f800000 or (aa and not 0x800000<=aa<0x7f800000):raise AssertionError('original exceptional DIVSS requires implementation')
 sign=(a^b)&0x80000000
 if not aa:return sign,control
 value=lambda bits:struct.unpack('<f',struct.pack('<I',bits))[0]
 exact=Fraction(value(aa))/Fraction(value(bb))
 near=struct.unpack('<I',struct.pack('<f',float(exact)))[0]
 if not 0x800001<=near<0x7f7fffff:raise AssertionError('original boundary-result DIVSS requires implementation')
 options=[(bits,Fraction(value(bits)))for bits in range(near-1,near+2)]
 mode=(control>>13)&3
 if not mode:chosen=min(options,key=lambda p:(abs(p[1]-exact),p[0]&1))
 elif (mode==1 and sign)or(mode==2 and not sign):chosen=min((p for p in options if p[1]>=exact),key=lambda p:p[1])
 else:chosen=max((p for p in options if p[1]<=exact),key=lambda p:p[1])
 inexact=chosen[1]!=exact
 if inexact and not control&0x1000:raise AssertionError('original unmasked precision delivery requires implementation')
 return chosen[0]|sign,control|(0x20 if inexact else 0)
def extend(im,functions):
 global BOUNDARY
 result=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return result
def driver_extra(driver):
 marker='/* EXTRA_OUTPUT */'
 if driver.count(marker)!=1:raise AssertionError('missing unique MXCSR output marker')
 driver=driver.replace(marker,marker+'\n/* FP_OUTPUT */')
 driver=previous.driver_extra(driver)
 return driver.replace('/* FP_OUTPUT */','uint64_t fp_state=c.mxcsr;if(fwrite(&fp_state,1,8,output)!=8)return 5;')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global OBSERVATIONS
  OBSERVATIONS=[]
  super().__init__(im,uc,bindings,functions)
  self.divisions={i.address:i for f in functions for i in f.instructions.values()if i.mnemonic=='divss'};self.pending=None
 def setup(self):
  super().setup();self.pending=None
 def finish_division(self):
  if self.pending is None:return
  register,result,before,after=self.pending
  if self.uc.reg_read(register)&0xffffffff!=result:raise AssertionError('original DIVSS result differs from independent rational oracle')
  status=self.uc.reg_read(ux.UC_X86_REG_MXCSR)
  if status not in(before,after):raise AssertionError('unexpected original DIVSS status')
  self.uc.reg_write(ux.UC_X86_REG_MXCSR,after);self.pending=None
 def hook(self,address):
  self.finish_division()
  if address in self.divisions:
   ins=self.divisions[address];dst=getattr(ux,'UC_X86_REG_'+ins.reg_name(ins.operands[0].reg).upper());a=self.uc.reg_read(dst)&0xffffffff;operand=ins.operands[1]
   if operand.type==x86.X86_OP_REG:b=self.uc.reg_read(getattr(ux,'UC_X86_REG_'+ins.reg_name(operand.reg).upper()))&0xffffffff
   else:
    m=operand.mem
    reg=lambda r:0 if not r else ins.address+ins.size if r==x86.X86_REG_RIP else self.uc.reg_read(getattr(ux,'UC_X86_REG_'+ins.reg_name(r).upper()))
    b=self.read((reg(m.base)+reg(m.index)*m.scale+m.disp)&((1<<64)-1),4)
   before=self.uc.reg_read(ux.UC_X86_REG_MXCSR);result,after=normal_division(a,b,before)
   OBSERVATIONS.append((a,b,before,result,after));self.pending=(dst,result,before,after)
  return super().hook(address)
 def tail(self):
  self.finish_division()
  result=super().tail();self.tail_size+=8
  return result+struct.pack('<Q',self.uc.reg_read(ux.UC_X86_REG_MXCSR))
def validate_hardware_observations(directory):
 data=(directory/'original-divss-observations.bin').read_bytes()
 if len(data)%20:raise AssertionError('invalid original DIVSS observation records')
 if not data:return {'required':False,'observations':0}
 fingerprint=14695981039346656037
 for byte in data:fingerprint=((fingerprint^byte)*1099511628211)&((1<<64)-1)
 result=json.loads((directory/'native-fp-observations.json').read_text())
 if not result.get('passed')or not result.get('result_and_full_MXCSR')or result.get('original_DIVSS_observations_checked_on_x86')!=len(data)//20 or result.get('input_fnv1a64')!=f'{fingerprint:016x}':raise AssertionError('missing/stale native x86 original DIVSS validation')
 return result
if __name__=='__main__':
 from crt_prefix import prepare,check
 p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True);a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=1);a.add_argument('--callbacks',type=int,default=1536);a.add_argument('--targets',type=Path);a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True);a=p.parse_args()
 if a.mode=='prepare':
  cpp_batch.CPP_COUNT=a.callbacks
  if a.targets:cpp_batch.OBSERVED_TARGETS=[int(v,0)for v in json.loads(a.targets.read_text())['targets']]
  prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='fp_cpp',entry_only=True);file=a.directory/'oracle.json';d=json.loads(file.read_text());d.update(original_cpp_callbacks_selected=a.callbacks,original_cpp_callback_addresses=list(map(hex,cpp_batch.SELECTED)),original_static_page_addresses=list(map(hex,cpp_pages.STATIC_LAYOUT)),original_static_page_bytes=cpp_pages.PAGE,static_image_coverage='complete original CPU/modeled service output image pages; not all PE memory',mxcsr_initial='0x1f80',mxcsr_final_compared=True,original_divss_observations=json.loads((a.directory/'original-divss-observations.json').read_text())['observations'],oracle_status_correction='Unicorn omits DIVSS precision status; independent rational fixture, requires per-observation native x86 validation',fp_scope='normal finite DIVSS (or zero numerator), all four rounding modes, masked precision status; exceptional/denormal/unmasked precision delivery explicitly unsupported');file.write_text(json.dumps(d,indent=2)+'\n')
 else:
  validation=validate_hardware_observations(a.directory)
  check(a.directory,a.actual,a.output)
  result=json.loads(a.output.read_text());result['native_x86_original_fp_validation']=validation;a.output.write_text(json.dumps(result,indent=2)+'\n')
