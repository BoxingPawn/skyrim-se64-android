#!/usr/bin/env python3
"""Original first INI copy from the supplied GOG asset into owned directories.

The original source bytes and generated output stay private. No original asset
is embedded in this tools repository. Stops before FindWindowA, no window.
"""
import hashlib,json,struct
from unicorn import x86_const as ux
from lift import constant
import file_probe_prefix as previous
import folders_prefix,system_metrics_prefix
from crt_prefix import TEB
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
SOURCE_BYTES=None
COPY_CALLS=[]
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('file_copy64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit SE_TARGET before original FindWindowA, after original default INI copy to owned native folders'
FRONTIER_DESCRIPTION='original directory/INI setup; main-first pending children, no window enumeration/creation/render/game boot'
def extend(im,functions):
 global BOUNDARY
 if SOURCE_BYTES is None or not 0<len(SOURCE_BYTES)<=1048576:raise ValueError('explicit private original source-file fixture required')
 roots=previous.extend(im,functions);BOUNDARY=system_metrics_prefix.BOUNDARY;return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* COPY_'+marker+' */')
 driver=previous.driver_extra(driver)
 includes='''#include "file_copy64.h"
#define SOURCE_FILE_BYTES %d
static const SeSourceFile64 source_files[]={{"Skyrim_default.ini","./source-file.bin"}};
static const SeFileCopy64 file_copy_state={source_files,1,&folder_state};
static uint64_t copy_state[5];static uint8_t copy_source[SOURCE_FILE_BYTES],copy_dest[SOURCE_FILE_BYTES];
static int fixture_file_bytes(int fd,uint8_t*out){
 struct stat st;if(fd<0)return 0;if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size!=SOURCE_FILE_BYTES){close(fd);return 0;}
 size_t used=0;while(used<SOURCE_FILE_BYTES){ssize_t n=read(fd,out+used,SOURCE_FILE_BYTES-used);if(n<0&&errno==EINTR)continue;if(n<=0){close(fd);return 0;}used+=(size_t)n;}return close(fd)==0;
}
static int fixture_copy_file(SeCpu*c){
 if(copy_state[0])return c->error=SE_TARGET;uint64_t destination=se_winarg(c,1);int result=se_copy_file_a_import(c,&file_copy_state);if(result)return result;
 copy_state[0]=1;copy_state[1]=c->r[0];copy_state[2]=c->last_error;if(!c->r[0])return c->error=SE_TARGET;
 if(!fixture_file_bytes(open("./source-file.bin",O_RDONLY|O_CLOEXEC|O_NOFOLLOW),copy_source))return c->error=SE_TARGET;
 char leaf[260];uint32_t error;int parent=se_folder_parent(c,&folder_state,destination,leaf,&error);if(c->error||parent<0)return c->error?c->error:(c->error=SE_TARGET);
 int fd=openat(parent,leaf,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);close(parent);if(!fixture_file_bytes(fd,copy_dest))return c->error=SE_TARGET;
 copy_state[3]=SOURCE_FILE_BYTES;copy_state[4]=SOURCE_FILE_BYTES;return 0;
}'''%len(SOURCE_BYTES)
 driver=driver.replace('/* COPY_EXTRA_INCLUDES */',includes)
 driver=driver.replace('/* COPY_EXTRA_INITIALIZE */','if(n>4){memset(copy_state,0,sizeof(copy_state));memset(copy_source,0,sizeof(copy_source));memset(copy_dest,0,sizeof(copy_dest));}')
 return driver.replace('/* COPY_EXTRA_OUTPUT */','if(copy_state[0]!=1||fwrite(copy_state,8,5,output)!=5||fwrite(copy_source,1,sizeof(copy_source),output)!=sizeof(copy_source)||fwrite(copy_dest,1,sizeof(copy_dest),output)!=sizeof(copy_dest))return 5;')
def finalize_driver(directory):
 previous.finalize_driver(directory);(directory/'source-file.bin').write_bytes(SOURCE_BYTES);p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),native_folder_scope='fresh owned helper directories plus original default INI copied privately; no general game file engine or user-save access',native_file_scope='actual native ordinary-file copy from private read-only GOG source fixture into fresh owned known-folder roots; metadata/streams/ACLs/open-file engine unimplemented',original_copy_calls=COPY_CALLS,source_file_bytes=len(SOURCE_BYTES),source_file_sha256=hashlib.sha256(SOURCE_BYTES).hexdigest(),file_snapshot='full actual source and copied file bytes compared, not all filesystem state');p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global COPY_CALLS
  super().__init__(im,uc,bindings,functions);self.copy_file_imports={int(b['thunk'],16)for b in bindings if b['name']=='CopyFileA'};COPY_CALLS=[];self.file_copies=COPY_CALLS
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_copy_file(c);'for a in self.copy_file_imports]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.copy_file_imports:return super().hook(address)
  source=self.bytestring(self.uc.reg_read(ux.UC_X86_REG_RCX));dest=self.bytestring(self.uc.reg_read(ux.UC_X86_REG_RDX));fail=self.uc.reg_read(ux.UC_X86_REG_R8)&0xffffffff
  if self.file_copies or source!=b'Skyrim_default.ini' or fail!=1 or dest.rsplit(b'\\',1)[0]not in self.native_directories or not any(dest.startswith(root+b'\\')for root in folders_prefix.FOLDERS.values()):raise AssertionError('original copy outside declared first missing-INI profile')
  error=int.from_bytes(self.uc.mem_read(TEB+0x68,4),'little');self.file_copies.append({'source':source.decode('ascii'),'destination':dest.decode('ascii'),'fail_if_exists':True,'result':1,'last_error':error});self.service_hits.add('CopyFileA');self.ret(1);return True
 def tail(self):
  parent=super().tail();self.tail_size+=40+2*len(SOURCE_BYTES)
  if len(self.file_copies)!=1:raise AssertionError('original single INI copy not reached')
  d=self.file_copies[0];return parent+struct.pack('<5Q',1,1,d['last_error'],len(SOURCE_BYTES),len(SOURCE_BYTES))+SOURCE_BYTES+SOURCE_BYTES
