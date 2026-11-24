#!/usr/bin/env python3
"""Original callback group with independently modeled narrow Win64 formatting."""
import argparse,importlib,json,struct
from pathlib import Path
from unicorn import x86_const as ux
from lift import constant
import cpp_pages as previous
import cpp_batch
import heap_complete_prefix as vm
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
  super().__init__(im,uc,bindings,functions);self.format_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in('__stdio_common_vsprintf_s','__stdio_common_vsprintf')}
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return se_crt_import(c,&crt,{"SE_CRT_VSPRINTF_S"if name.endswith("_s")else"SE_CRT_VSPRINTF"});'for a,name in self.format_imports.items()]
 def bytestring(self,address):
  if not address:raise AssertionError('original NULL string outside format contract')
  result=bytearray()
  for i in range(4096):
   if vm.VM<=address+i<vm.VM+vm.VM_SIZE:self.check_vm(address+i,1)
   value=self.read(address+i,1)
   if not value:return bytes(result)
   result.append(value)
  raise AssertionError('original format string exceeds bounded contract')
 def hook(self,address):
  if address not in self.format_imports:return super().hook(address)
  u=self.uc;rsp=u.reg_read(ux.UC_X86_REG_RSP);options=u.reg_read(ux.UC_X86_REG_RCX);buffer=u.reg_read(ux.UC_X86_REG_RDX);count=u.reg_read(ux.UC_X86_REG_R8);fmt=self.bytestring(u.reg_read(ux.UC_X86_REG_R9));locale=self.read(rsp+40);arguments=self.read(rsp+48)
  secure=self.format_imports[address].endswith('_s')
  if options not in ((0,4)if secure else(0,1,4,5))or locale or not count or(secure and count>4096):raise AssertionError('original formatting mode outside bounded contract')
  output=bytearray();index=0
  while index<len(fmt):
   ch=fmt[index];index+=1
   if ch!=37:output.append(ch);continue
   if index==len(fmt):raise AssertionError('incomplete original formatting conversion')
   ch=chr(fmt[index]);index+=1
   if ch=='%':output.append(37);continue
   bits=32
   if ch=='l':
    if fmt[index:index+1]!=b'l' or index+1>=len(fmt):raise AssertionError('unsupported original format length')
    index+=1;ch=chr(fmt[index]);index+=1;bits=64
    if ch not in('d','i','u','x','X'):raise AssertionError('unsupported original ll conversion')
   raw=self.read(arguments);arguments+=8
   if ch=='s':output+=self.bytestring(raw)
   elif ch in ('i','d'):
    signed=raw&((1<<bits)-1)
    if signed>>(bits-1):signed-=1<<bits
    output+=str(signed).encode('ascii')
   elif ch=='u':output+=str(raw&((1<<bits)-1)).encode('ascii')
   elif ch in ('x','X'):output+=format(raw&((1<<bits)-1),ch).encode('ascii')
   elif ch=='c':output.append(raw&255)
   elif ch=='f':
    exponent=(raw>>52)&2047
    if self.uc.reg_read(ux.UC_X86_REG_MXCSR)&0x6000 or exponent==2047 or(not exponent and raw&0xfffffffffffff):raise AssertionError('float formatting outside finite normal/zero nearest C-locale contract')
    output+=format(struct.unpack('<d',raw.to_bytes(8,'little'))[0],'.6f').encode('ascii')
   else:raise AssertionError('original formatting conversion requires implementation: '+ch)
  if len(output)>=min(count,4096):raise AssertionError('original formatting overflow requires invalid-handler fixture')
  if self.image_base<=buffer<self.image_base+len(self.pristine):self.static_write(u,0,buffer,count if secure else len(output)+1,0,None)
  if vm.VM<=buffer<vm.VM+vm.VM_SIZE:self.check_vm(buffer,len(output)+1)
  u.mem_write(buffer,bytes(output)+b'\0');self.service_hits.add(self.format_imports[address]);self.ret(len(output));return True
if __name__=='__main__':
 from crt_prefix import prepare,check
 p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True);a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=1);a.add_argument('--callbacks',type=int,default=1024);a.add_argument('--targets',type=Path);a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True);a=p.parse_args()
 if a.mode=='prepare':
  cpp_batch.CPP_COUNT=a.callbacks
  if a.targets:cpp_batch.OBSERVED_TARGETS=[int(v,0)for v in json.loads(a.targets.read_text())['targets']]
  prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='format_cpp',entry_only=True);file=a.directory/'oracle.json';d=json.loads(file.read_text());d.update(original_cpp_callbacks_selected=a.callbacks,original_cpp_callback_addresses=list(map(hex,cpp_batch.SELECTED)),original_static_page_addresses=list(map(hex,previous.STATIC_LAYOUT)),original_static_page_bytes=previous.PAGE,static_image_coverage='complete pages with original CPU/modeled service writes; not all PE memory');file.write_text(json.dumps(d,indent=2)+'\n')
 else:check(a.directory,a.actual,a.output)
