#!/usr/bin/env python3
"""Original first file-attribute call, stopped at its actual return address.

The recorded GOG data root has no NullStream entry. Provision only an owned
Game/data directory for this missing-file query, not a fake complete install.
All original startup instructions and preceding calls remain unchanged.
"""
import json,struct
from unicorn import x86_const as ux
from lift import constant
import current_directory_prefix as previous
from crt_prefix import TEB
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x140d18bf6
QUERY=b'Z:\\SE64\\Game\\data\\NullStream'
ATTRIBUTE_CALLS=[]
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('file_attributes64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='exact pre-instruction stop0x140d18bf6 after original first GetFileAttributesExA returns missing NullStream'
FRONTIER_DESCRIPTION='original startup through actual missing data/NullStream attribute query; main-first pending children, no window/render/boot'
def extend(im,functions):
 roots=previous.extend(im,functions)
 owners=[f for f in functions if BOUNDARY in f.instructions]
 if len(owners)!=1:raise ValueError('single original GetFileAttributesExA return owner required')
 owners[0].prefix_stops.add(BOUNDARY);return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* ATTR_'+marker+' */')
 driver=previous.driver_extra(driver)
 includes='''#include "file_attributes64.h"
static const SeFolder64 attribute_mapping={0,"Z:\\\\SE64\\\\Game","./Game"};
static const SeFolders64 attribute_folders={&attribute_mapping,1};
static const SeFileAttributes64 attribute_state={&attribute_folders,"Z:\\\\SE64\\\\Game"};
static uint64_t attribute_calls[3];
static int fixture_file_attributes(SeCpu*c){
 if(attribute_calls[0])return c->error=SE_TARGET;int result=se_file_attributes_ex_a_import(c,&attribute_state);if(result)return result;
 attribute_calls[0]=1;attribute_calls[1]=c->r[0];attribute_calls[2]=c->last_error;return 0;
}'''
 driver=driver.replace('/* ATTR_EXTRA_INCLUDES */',includes)
 driver=driver.replace('/* ATTR_EXTRA_INITIALIZE */','if(n>4){memset(attribute_calls,0,sizeof(attribute_calls));if(mkdir("./Game",0700)&&errno!=EEXIST)abort();if(mkdir("./Game/data",0700)&&errno!=EEXIST)abort();}')
 return driver.replace('/* ATTR_EXTRA_OUTPUT */','if(attribute_calls[0]!=1||fwrite(attribute_calls,8,3,output)!=3)return 5;')
def finalize_driver(directory):
 previous.finalize_driver(directory)
 p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),original_file_attribute_calls=ATTRIBUTE_CALLS,file_attribute_fixture='fresh owned Game/data with missing NullStream; matches source-data absence, not a complete native GOG install',native_file_attribute_scope='real native fstatat missing-file result; actual success metadata separately contract-tested',class_registration_executed=False);p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global ATTRIBUTE_CALLS
  super().__init__(im,uc,bindings,functions);self.attribute_imports={int(b['thunk'],16)for b in bindings if b['name']=='GetFileAttributesExA'};ATTRIBUTE_CALLS=[];self.attribute_calls=ATTRIBUTE_CALLS
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_file_attributes(c);'for a in self.attribute_imports]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.attribute_imports:return super().hook(address)
  path=self.bytestring(self.uc.reg_read(ux.UC_X86_REG_RCX));level=self.uc.reg_read(ux.UC_X86_REG_RDX)&0xffffffff;out=self.uc.reg_read(ux.UC_X86_REG_R8)
  if self.attribute_calls or path!=QUERY or level!=0:raise AssertionError('original query outside recorded missing NullStream profile')
  self.uc.mem_write(TEB+0x68,struct.pack('<I',2));self.attribute_calls.append({'path':path.decode('ascii'),'info_level':level,'output_pointer':hex(out),'result':0,'last_error':2,'output_untouched':True});self.service_hits.add('GetFileAttributesExA');self.ret(0);return True
 def tail(self):
  parent=super().tail();self.tail_size+=24
  if len(self.attribute_calls)!=1:raise AssertionError('original first file attribute query not reached')
  return parent+struct.pack('<3Q',1,0,2)
