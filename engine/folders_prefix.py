#!/usr/bin/env python3
"""Original WinMain known-folder startup, backed by owned test directories.

Only folder queries; all guest file opening/writing remains unsupported. This
prefix stops before FindWindowA and does not create a game window.
"""
import json
from unicorn import x86_const as ux
from lift import constant
import system_metrics_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('folders64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit SE_TARGET before original FindWindowA query, after sandbox-backed known-folder queries'
FRONTIER_DESCRIPTION='original WinMain startup folder queries only; main-first pending children, no file opening/window/render/boot'
FOLDERS={28:b'Z:\\SE64\\LocalAppData',5:b'Z:\\SE64\\Documents'}
def extend(im,functions):
 global BOUNDARY
 roots=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* FOLDER_'+marker+' */')
 driver=previous.driver_extra(driver)
 includes='''#include "folders64.h"
#include <errno.h>
static const SeFolder64 folder_mappings[]={{28,"Z:\\\\SE64\\\\LocalAppData","./LocalAppData"},{5,"Z:\\\\SE64\\\\Documents","./Documents"}};
static const SeFolders64 folder_state={folder_mappings,2};'''
 driver=driver.replace('/* FOLDER_EXTRA_INCLUDES */',includes)
 # Fixture provisioning in the explicitly owned helper working directory,
 # not an implementation of a guest mkdir/file service.
 return driver.replace('/* FOLDER_EXTRA_INITIALIZE */','if(n>4){if(mkdir("./LocalAppData",0700)&&errno!=EEXIST)abort();if(mkdir("./Documents",0700)&&errno!=EEXIST)abort();}')
def finalize_driver(directory):
 previous.finalize_driver(directory);p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),folder_mappings={str(k):v.decode('ascii')for k,v in FOLDERS.items()},native_folder_scope='owned helper cwd/LocalAppData and cwd/Documents; query only, no guest file opening');p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  super().__init__(im,uc,bindings,functions);self.folder_imports={int(b['thunk'],16)for b in bindings if b['name']=='SHGetFolderPathA'}
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return se_folder_path_a_import(c,&folder_state);'for a in self.folder_imports]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.folder_imports:return super().hook(address)
  folder=self.uc.reg_read(ux.UC_X86_REG_RDX)&0xffffffff;flags=self.uc.reg_read(ux.UC_X86_REG_R9)&0xffffffff
  if self.uc.reg_read(ux.UC_X86_REG_RCX)or self.uc.reg_read(ux.UC_X86_REG_R8)or flags or folder not in FOLDERS:raise AssertionError('original folder query outside configured current-user sandbox')
  stack=self.uc.reg_read(ux.UC_X86_REG_RSP);dest=int.from_bytes(self.uc.mem_read(stack+40,8),'little')
  path=FOLDERS[folder]+b'\0';self.uc.mem_write(dest,path);self.service_hits.add('SHGetFolderPathA');self.ret(0);return True
