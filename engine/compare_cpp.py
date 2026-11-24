#!/usr/bin/env python3
"""Original startup with bounded case-insensitive narrow comparisons."""
import argparse,json
from pathlib import Path
from unicorn import x86_const as ux
from lift import constant
import copy_cpp as previous
import cpp_pages,cpp_batch,heap_complete_prefix as vm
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
  super().__init__(im,uc,bindings,functions);self.compare_imports={int(b['thunk'],16)for b in bindings if b['name']=='_strnicmp'}
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return se_crt_import(c,&crt,SE_CRT_STRNICMP);'for a in self.compare_imports]
 def hook(self,address):
  if address not in self.compare_imports:return super().hook(address)
  left,right,count=[self.uc.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8)]
  if not left or not right:raise AssertionError('original null bounded comparison requires invalid handler')
  result=0
  for i in range(min(count,4096)):
   for p in(left+i,right+i):
    if vm.VM<=p<vm.VM+vm.VM_SIZE:self.check_vm(p,1)
   a=bytes([self.read(left+i,1)]).lower()[0];b=bytes([self.read(right+i,1)]).lower()[0]
   if a!=b or not a:result=a-b;break
  else:
   if count>4096:raise AssertionError('original bounded comparison exceeds fixture bound')
  self.service_hits.add('_strnicmp');self.ret(result&0xffffffff);return True
if __name__=='__main__':
 from crt_prefix import prepare,check
 p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True);a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=1);a.add_argument('--callbacks',type=int,default=1536);a.add_argument('--targets',type=Path);a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True);a=p.parse_args()
 if a.mode=='prepare':
  cpp_batch.CPP_COUNT=a.callbacks
  if a.targets:cpp_batch.OBSERVED_TARGETS=[int(v,0)for v in json.loads(a.targets.read_text())['targets']]
  prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='compare_cpp',entry_only=True);file=a.directory/'oracle.json';d=json.loads(file.read_text());d.update(original_cpp_callbacks_selected=a.callbacks,original_cpp_callback_addresses=list(map(hex,cpp_batch.SELECTED)),original_static_page_addresses=list(map(hex,cpp_pages.STATIC_LAYOUT)),original_static_page_bytes=cpp_pages.PAGE,static_image_coverage='complete original CPU/modeled service output image pages; not all PE memory');file.write_text(json.dumps(d,indent=2)+'\n')
 else:check(a.directory,a.actual,a.output)
