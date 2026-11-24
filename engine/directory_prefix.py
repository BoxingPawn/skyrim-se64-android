#!/usr/bin/env python3
"""Original startup mkdir sequence on native owned folders, before file access."""
import json,struct
from unicorn import x86_const as ux
from lift import constant
import folder_strings_prefix as previous
from crt_prefix import TEB
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('directory64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit SE_TARGET before original _access file query, after native owned directory creation'
FRONTIER_DESCRIPTION='original startup directory creation; main-first pending children, no guest file opening/window/render/boot'
def extend(im,functions):
 global BOUNDARY
 roots=previous.extend(im,functions);imports=[e for d in im.pe.DIRECTORY_ENTRY_IMPORT for e in d.imports];indices=[i for i,e in enumerate(imports)if e.name==b'_access']
 if len(indices)!=1:raise ValueError('single original _access boundary required')
 BOUNDARY=0x7001000000+16*indices[0];return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* DIRECTORY_'+marker+' */')
 driver=previous.driver_extra(driver)
 includes='''#include "directory64.h"
static struct{uint8_t path[260];uint32_t result,error,exists;} directory_calls[16];static uint64_t directory_count;
static int fixture_create_directory(SeCpu*c){
 if(directory_count==16)return c->error=SE_TARGET;unsigned index=(unsigned)directory_count;uint64_t path=se_winarg(c,0);
 for(unsigned i=0;i<260;++i){directory_calls[index].path[i]=(uint8_t)se_load(c,path+i,1);if(c->error)return c->error;if(!directory_calls[index].path[i])break;}
 int rc=se_create_directory_a_import(c,&folder_state);if(rc)return rc;
 directory_calls[index].result=(uint32_t)c->r[0];directory_calls[index].error=c->last_error;
 char leaf[260];uint32_t error;int fd=se_folder_parent(c,&folder_state,path,leaf,&error);if(c->error)return c->error;
 if(fd>=0){struct stat st;directory_calls[index].exists=!fstatat(fd,leaf,&st,AT_SYMLINK_NOFOLLOW)&&S_ISDIR(st.st_mode);close(fd);}
 ++directory_count;return 0;
}'''
 driver=driver.replace('/* DIRECTORY_EXTRA_INCLUDES */',includes)
 driver=driver.replace('/* DIRECTORY_EXTRA_INITIALIZE */','if(n>4){directory_count=0;memset(directory_calls,0,sizeof(directory_calls));}')
 return driver.replace('/* DIRECTORY_EXTRA_OUTPUT */','if(fwrite(&directory_count,8,1,output)!=1)return 5;for(unsigned i=0;i<16;++i){if(fwrite(directory_calls[i].path,1,260,output)!=260||fwrite(&directory_calls[i].result,4,1,output)!=1||fwrite(&directory_calls[i].error,4,1,output)!=1||fwrite(&directory_calls[i].exists,4,1,output)!=1)return 5;}')
def finalize_driver(directory):
 previous.finalize_driver(directory);p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),original_directory_calls=DIRECTORY_CALLS,directory_snapshot='ordered path/BOOL/LastError/actual fstatat directory existence; no file content comparison',native_folder_scope='fresh owned helper working directory, exact-case ASCII roots; no guest file open/copy');p.write_text(json.dumps(d,indent=2)+'\n')
DIRECTORY_CALLS=[]
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global DIRECTORY_CALLS
  super().__init__(im,uc,bindings,functions);self.directory_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in('CreateDirectoryA','GetLastError')};self.native_directories=set(previous.previous.FOLDERS.values());DIRECTORY_CALLS=[];self.directory_calls=DIRECTORY_CALLS
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_create_directory(c);'for a,name in self.directory_imports.items()if name=='CreateDirectoryA']
 def hook(self,address):
  self.finish_division();self.finish_fp();name=self.directory_imports.get(address)
  if name is None:return super().hook(address)
  error=int.from_bytes(self.uc.mem_read(TEB+0x68,4),'little');self.service_hits.add(name)
  if name=='GetLastError':self.ret(error);return True
  path=self.bytestring(self.uc.reg_read(ux.UC_X86_REG_RCX))
  if self.uc.reg_read(ux.UC_X86_REG_RDX)or not any(path==root or path.startswith(root+b'\\')for root in previous.previous.FOLDERS.values())or len(path)>=260:raise AssertionError('original mkdir outside mapped sandbox/default security')
  if len(self.directory_calls)==16:raise AssertionError('bounded original mkdir sequence exceeded')
  normalized=path.rstrip(b'\\')
  if normalized in self.native_directories:result=0;error=183
  elif normalized.rsplit(b'\\',1)[0]not in self.native_directories:result=0;error=3
  else:self.native_directories.add(normalized);result=1
  self.uc.mem_write(TEB+0x68,struct.pack('<I',error));self.directory_calls.append({'path':path.decode('ascii'),'result':result,'last_error':error,'directory_exists':normalized in self.native_directories});self.ret(result);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8+16*272;out=struct.pack('<Q',len(self.directory_calls))
  for i in range(16):
   if i<len(self.directory_calls):d=self.directory_calls[i];path=d['path'].encode('ascii');out+=path.ljust(260,b'\0')+struct.pack('<III',d['result'],d['last_error'],d['directory_exists'])
   else:out+=bytes(272)
  return parent+out
