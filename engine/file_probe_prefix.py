#!/usr/bin/env python3
"""Original first INI existence check on owned native startup directories."""
import json,struct
from unicorn import x86_const as ux
from lift import constant
import directory_prefix as previous
import folders_prefix
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('file_probe64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit SE_TARGET before original CopyFileA call, after native INI existence query'
FRONTIER_DESCRIPTION='original startup directory creation and first INI probe; main-first pending children, no guest file copying/window/render/boot'
def extend(im,functions):
 global BOUNDARY
 roots=previous.extend(im,functions);imports=[e for d in im.pe.DIRECTORY_ENTRY_IMPORT for e in d.imports];indices=[i for i,e in enumerate(imports)if e.name==b'CopyFileA']
 if len(indices)!=1:raise ValueError('single CopyFileA boundary required')
 BOUNDARY=0x7001000000+16*indices[0];return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* PROBE_'+marker+' */')
 driver=previous.driver_extra(driver)
 includes='''#include "file_probe64.h"
static uint64_t access_count;static uint32_t access_results[16],access_errnos[16];
static int fixture_access_exists(SeCpu*c){
 if(access_count==16)return c->error=SE_TARGET;int result=se_access_exists_import(c,&crt,&folder_state);if(result)return result;
 access_results[access_count]=(uint32_t)c->r[0];access_errnos[access_count]=(uint32_t)se_load(c,crt.base+CRT_ERRNO,4);if(c->error)return c->error;++access_count;return 0;
}'''
 driver=driver.replace('/* PROBE_EXTRA_INCLUDES */',includes)
 driver=driver.replace('/* PROBE_EXTRA_INITIALIZE */','if(n>4){access_count=0;memset(access_results,0,sizeof(access_results));memset(access_errnos,0,sizeof(access_errnos));}')
 return driver.replace('/* PROBE_EXTRA_OUTPUT */','if(fwrite(&access_count,8,1,output)!=1||fwrite(access_results,4,16,output)!=16||fwrite(access_errnos,4,16,output)!=16)return 5;')
def finalize_driver(directory):
 previous.finalize_driver(directory);p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),original_access_queries=ACCESS_QUERIES,initial_file_profile='no files in fresh owned native known-folder roots',native_file_scope='mode0 existence only, no original file copy/open');p.write_text(json.dumps(d,indent=2)+'\n')
ACCESS_QUERIES=[]
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global ACCESS_QUERIES
  super().__init__(im,uc,bindings,functions);self.access_imports={int(b['thunk'],16)for b in bindings if b['name']=='_access'};ACCESS_QUERIES=[];self.access_queries=ACCESS_QUERIES
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_access_exists(c);'for a in self.access_imports]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.access_imports:return super().hook(address)
  if self.uc.reg_read(ux.UC_X86_REG_RDX)&0xffffffff:raise AssertionError('original access mode outside existence-only profile')
  path=self.bytestring(self.uc.reg_read(ux.UC_X86_REG_RCX))
  if not any(path==root or path.startswith(root+b'\\')for root in folders_prefix.FOLDERS.values()):raise AssertionError('original access outside owned mapped roots')
  if len(self.access_queries)==16:raise AssertionError('bounded original access query count')
  exists=path in self.native_directories;result=0 if exists else 0xffffffff
  errno=self.read(BASE+12,4)if exists else 2
  if not exists:self.write(BASE+12,2,4)
  self.access_queries.append({'path':path.decode('ascii'),'exists':exists,'result':result,'errno':errno});self.service_hits.add('_access');self.ret(result);return True
 def tail(self):
  parent=super().tail();self.tail_size+=136;results=[d['result']for d in self.access_queries];errors=[d['errno']for d in self.access_queries]
  return parent+struct.pack('<Q32I',len(results),*(results+[0]*(16-len(results))+errors+[0]*(16-len(errors))))
