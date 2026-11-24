#!/usr/bin/env python3
"""Actual original Plugins.txt open on an explicitly fresh native profile.

Only the observed missing Plugins.txt branch is admitted by this oracle.
The native provider opens real files and has independent positive-file tests.
A later strict boundary must come from discovery; discovery is never proof.
"""
import json,struct
from unicorn import x86_const as ux
from lift import constant
from crt_prefix import TEB
import ini_configuration_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x7ffffffffffffff0
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('file_streams64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='selected actual original frontier after missing Plugins.txt open; no window/menu/boot'
FRONTIER_DESCRIPTION='original configuration and native readonly fopen_s on fresh owned Plugins.txt-absent profile'
CALLS=[]
def extend(image,functions):return previous.extend(image,functions)
def driver_extra(driver):
 for marker in ('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT','EXTRA_FINALIZE'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* PLUGINS_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* PLUGINS_EXTRA_INCLUDES */','''#include "file_streams64.h"
static SeStreams64 plugin_streams;static int plugin_streams_ready;
static uint64_t plugin_open_count,plugin_open_calls[16][7];
static int fixture_plugin_open(SeCpu*c){
 if(plugin_open_count==16)return c->error=SE_TARGET;uint64_t*row=plugin_open_calls[plugin_open_count];for(unsigned i=0;i<3;++i)row[i]=se_winarg(c,i);if(c->error)return c->error;
 int result=se_fopen_s_import(c,&plugin_streams,&crt);if(result)return result;
 row[3]=c->r[0];row[4]=se_load(c,row[0],8);row[5]=se_load(c,crt.base+CRT_ERRNO,4);row[6]=c->last_error;if(c->error)return c->error;++plugin_open_count;return 0;
}''')
 driver=driver.replace('/* PLUGINS_EXTRA_INITIALIZE */','''if(n>4){if(plugin_streams_ready)se_stream64_destroy(&plugin_streams);if(se_stream64_setup(&plugin_streams,&folder_state))abort();plugin_streams_ready=1;plugin_open_count=0;memset(plugin_open_calls,0,sizeof(plugin_open_calls));}''')
 driver=driver.replace('/* PLUGINS_EXTRA_OUTPUT */','''if(fwrite(&plugin_open_count,1,8,output)!=8||fwrite(plugin_open_calls,1,sizeof(plugin_open_calls),output)!=sizeof(plugin_open_calls))return 5;
 {struct stat st;const char*parent="./LocalAppData/Skyrim Special Edition GOG";const char*file="./LocalAppData/Skyrim Special Edition GOG/Plugins.txt";if(stat(parent,&st)||!S_ISDIR(st.st_mode)||lstat(file,&st)>=0||errno!=ENOENT)return 7;uint64_t state[3]={plugin_streams.sequence,plugin_streams.count,1};if(fwrite(state,1,sizeof(state),output)!=sizeof(state))return 5;}''')
 return driver.replace('/* PLUGINS_EXTRA_FINALIZE */','if(plugin_streams_ready)se_stream64_destroy(&plugin_streams);plugin_streams_ready=0;')
def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-plugin-stream-services.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'calls':CALLS,'profile':'fresh mapped LocalAppData game directory exists; Plugins.txt absent, audited natively','native_full_original_integration_verified':False,'original_Windows_UCRT_DLL_executed':False},indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,image,uc,bindings,functions):
  global CALLS
  super().__init__(image,uc,bindings,functions);self.plugin_open_imports={int(b['thunk'],16)for b in bindings if b['name']=='fopen_s'};CALLS=[];self.plugin_open_calls=CALLS
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_plugin_open(c);'for a in self.plugin_open_imports]
 def hook(self,address):
  if address not in self.plugin_open_imports:return super().hook(address)
  self.finish_division();self.finish_fp();args=[self.uc.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8)]
  path=self.bytestring(args[1]);mode=self.bytestring(args[2]);expected=b'Z:\\SE64\\LocalAppData\\Skyrim Special Edition GOG\\Plugins.txt'
  if path!=expected or mode!=b'r' or len(self.plugin_open_calls)==16:raise AssertionError('unmodeled original plugin stream request')
  if path.rsplit(b'\\',1)[0]not in self.native_directories:raise AssertionError('original plugin parent directory not created')
  if any(x['destination'].encode('ascii').lower()==path.lower()for x in self.file_copies):raise AssertionError('declared absent plugin file was copied')
  self.move_span(args[0],8,True);self.move_span(args[1],len(path)+1);self.move_span(args[2],len(mode)+1)
  self.write(args[0],0,8);self.write(BASE+12,2,4);self.write(TEB+0x68,2,4)
  self.plugin_open_calls.append(args+[2,0,2,2]);self.service_hits.add('fopen_s(explicit fresh-profile missing Plugins.txt)');self.ret(2);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8+16*56+24
  values=[len(self.plugin_open_calls)]+[v for row in self.plugin_open_calls for v in row]+[0]*((16-len(self.plugin_open_calls))*7)+[0,0,1]
  return parent+struct.pack('<'+'Q'*len(values),*values)
