#!/usr/bin/env python3
"""Original startup with independently modeled bounded narrow secure copying."""
import argparse,importlib,json
from pathlib import Path
from unicorn import x86_const as ux
from lift import constant
import format_cpp as previous
import cpp_pages,cpp_batch
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION=previous.FRONTIER_DESCRIPTION
prepare_image=previous.prepare_image
driver_extra=previous.driver_extra
finalize_driver=previous.finalize_driver
def extend(im,functions):
 global BOUNDARY
 result=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return result
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  super().__init__(im,uc,bindings,functions);self.copy_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in('strncpy_s','strcpy_s')}
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return se_crt_import(c,&crt,{"SE_CRT_STRCPY_S"if name=="strcpy_s"else"SE_CRT_STRNCPY_S"});'for a,name in self.copy_imports.items()]
 def hook(self,address):
  if address not in self.copy_imports:return super().hook(address)
  u=self.uc;destination,capacity,source,count=[u.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)]
  if not destination or not source or not 0<capacity<=4096:raise AssertionError('original secure copy invalid mode requires handler fixture')
  value=self.bytestring(source);complete=self.copy_imports[address]=='strcpy_s';truncation=not complete and count==(1<<64)-1
  if complete:
   output=value;result=0
   if len(output)>=capacity:raise AssertionError('original strcpy_s range failure requires handler fixture')
  elif truncation:output=value[:capacity-1];result=80 if len(value)>=capacity else 0
  else:
   output=value[:count];result=0
   if len(output)>=capacity:raise AssertionError('original secure-copy range failure requires handler fixture')
  if destination<=source<destination+capacity or source<=destination<source+len(output)+1:raise AssertionError('original overlapping copy outside contract')
  if self.image_base<=destination<self.image_base+len(self.pristine):self.static_write(u,0,destination,capacity,0,None)
  u.mem_write(destination,output+b'\0');self.service_hits.add(self.copy_imports[address]);self.ret(result);return True
if __name__=='__main__':
 from crt_prefix import prepare,check
 p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True);a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=1);a.add_argument('--callbacks',type=int,default=1536);a.add_argument('--targets',type=Path);a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True);a=p.parse_args()
 if a.mode=='prepare':
  cpp_batch.CPP_COUNT=a.callbacks
  if a.targets:cpp_batch.OBSERVED_TARGETS=[int(v,0)for v in json.loads(a.targets.read_text())['targets']]
  prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='copy_cpp',entry_only=True);file=a.directory/'oracle.json';d=json.loads(file.read_text());d.update(original_cpp_callbacks_selected=a.callbacks,original_cpp_callback_addresses=list(map(hex,cpp_batch.SELECTED)),original_static_page_addresses=list(map(hex,cpp_pages.STATIC_LAYOUT)),original_static_page_bytes=cpp_pages.PAGE,static_image_coverage='complete original CPU/modeled service output image pages; not all PE memory');file.write_text(json.dumps(d,indent=2)+'\n')
 else:check(a.directory,a.actual,a.output)
