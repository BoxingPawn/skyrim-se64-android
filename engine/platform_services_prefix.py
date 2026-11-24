#!/usr/bin/env python3
"""Next original platform batch, toward the actual RegisterClassA boundary.

No invented success for missing services. The two observed NullStream paths
are verified absent in the supplied GOG tree. Native fstat performs the actual
queries against owned Game/Data fixtures with ASCII case folding enabled.
Every attribute result and tokenizer context is serialized, not only the last.
"""
import json,struct
from unicorn import x86_const as ux
from lift import constant
import current_directory_prefix as previous
from crt_prefix import TEB,STACK
from win_initializers import MODULE,EXPORTS,LOGICAL_PROCESSORS,LOGICAL_PROCESSOR_CALLS
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
MISSING=(b'Z:\\SE64\\Game\\data\\NullStream',b'Z:\\SE64\\Game\\NullStream',b'Z:\\SE64\\Game\\data\\Skyrim.ccc')
ATTRIBUTE_CALLS=[]
TOKEN_CALLS=[]
STACK_CLEARS=[]
WALL_TIME_CALLS=[]
RANDOM_CALLS=[]
SYSTEM_INFO_CALLS=[]
MODULE_LOAD_CALLS=[]
PROC_LOOKUPS=[]
WALL_TIME=1793113200 # Declared cold-profile UTC2026-10-27T15:00:00, not live time.
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('file_attributes64.h','string_token64.h','wall_time64.h','random32.h','system_info64.h','kernel_module64.h')
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit stop before original RegisterClassA; all earlier unresolved services remain errors'
FRONTIER_DESCRIPTION='original platform/file-path batch toward window-class registration; no window creation/render/boot'
def extend(im,functions):
 global BOUNDARY
 root=im.path.parent;data=root/'Data'
 if not data.is_dir()or any(p.name.casefold()=='nullstream'for p in root.iterdir())or any(p.name.casefold()in('nullstream','skyrim.ccc')for p in data.iterdir()):raise ValueError('recorded missing NullStream source profile changed')
 roots=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* PLATFORM_'+marker+' */')
 driver=previous.driver_extra(driver)
 includes='''#include "file_attributes64.h"
#include "string_token64.h"
#include "wall_time64.h"
#include "random32.h"
#include "system_info64.h"
#include "kernel_module64.h"
static const SeFolder64 platform_mapping={0,"Z:\\\\SE64\\\\Game","./Game"};
static const SeFolders64 platform_folders={&platform_mapping,1,SE_FOLDER_ASCII_CASEFOLD};
static const SeFileAttributes64 platform_attributes={&platform_folders,"Z:\\\\SE64\\\\Game"};
static struct{uint8_t path[260];uint32_t result,error;} platform_queries[16];
static uint64_t platform_query_count,platform_token_count,platform_tokens[128][5];
static uint64_t platform_time_count,platform_times[8][2];
static SeKernelModule64 platform_kernel;
static uint64_t platform_module_count,platform_modules[16][4];
static int fixture_platform_module(SeCpu*c,int release){
 if(platform_module_count==16)return c->error=SE_TARGET;unsigned index=(unsigned)platform_module_count;uint64_t arg=se_winarg(c,0);
 int result=release?se_kernel_free_library_import(c,&platform_kernel):se_kernel_load_library_w_import(c,&platform_kernel);if(result)return result;
 platform_modules[index][0]=(unsigned)release;platform_modules[index][1]=arg;platform_modules[index][2]=c->r[0];platform_modules[index][3]=platform_kernel.acquired;++platform_module_count;return 0;
}
static const SeSystemInfo64 platform_system={UINT64_C(0x10000),UINT64_C(0x7ffffffeffff),(UINT64_C(1)<<SE_WIN_DECLARED_LOGICAL_PROCESSORS64)-1,SE_WIN_DECLARED_LOGICAL_PROCESSORS64,4096,65536,6,0x0603};
static uint64_t platform_system_count,platform_system_destinations[8];static uint8_t platform_system_outputs[8][48];
static int fixture_platform_system(SeCpu*c){
 if(platform_system_count==8)return c->error=SE_TARGET;uint64_t out=se_winarg(c,0);int result=se_get_system_info_import(c,&platform_system);if(result)return result;
 uint8_t*data=se_ptr(c,out,48,0);if(!data)return c->error;platform_system_destinations[platform_system_count]=out;memcpy(platform_system_outputs[platform_system_count],data,48);++platform_system_count;return 0;
}
static _Thread_local SeRandom32 platform_random=SE_RANDOM32_INITIALIZER;
static uint64_t platform_random_count;static uint32_t platform_random_calls[128][4];
static int fixture_platform_random(SeCpu*c,int seed){
 if(platform_random_count==128)return c->error=SE_TARGET;unsigned index=(unsigned)platform_random_count;
 platform_random_calls[index][0]=seed?0:1;platform_random_calls[index][1]=seed?(uint32_t)se_winarg(c,0):0;if(c->error)return c->error;
 int result=seed?se_srand_import(c,&platform_random):se_rand_import(c,&platform_random);if(result)return result;
 platform_random_calls[index][2]=platform_random.value;platform_random_calls[index][3]=(uint32_t)c->r[0];++platform_random_count;return 0;
}
static int fixture_wall_clock(void*unused,uint64_t*out){(void)unused;*out=UINT64_C(1793113200);return 1;}
static int fixture_platform_time(SeCpu*c){
 if(platform_time_count==8)return c->error=SE_TARGET;uint64_t out=se_winarg(c,0);int result=se_wall_time64_import(c,fixture_wall_clock,NULL);if(result)return result;
 platform_times[platform_time_count][0]=out;platform_times[platform_time_count][1]=c->r[0];++platform_time_count;return 0;
}
static int fixture_platform_attributes(SeCpu*c){
 if(platform_query_count==16)return c->error=SE_TARGET;unsigned index=(unsigned)platform_query_count;uint64_t path=se_winarg(c,0);
 for(unsigned i=0;i<260;++i){platform_queries[index].path[i]=(uint8_t)se_load(c,path+i,1);if(c->error)return c->error;if(!platform_queries[index].path[i])break;}
 int result=se_file_attributes_ex_a_import(c,&platform_attributes);if(result)return result;
 platform_queries[index].result=(uint32_t)c->r[0];platform_queries[index].error=c->last_error;++platform_query_count;return 0;
}
static int fixture_platform_token(SeCpu*c){
 if(platform_token_count==128)return c->error=SE_TARGET;unsigned index=(unsigned)platform_token_count;
 for(unsigned i=0;i<3;++i)platform_tokens[index][i]=se_winarg(c,i);if(c->error)return c->error;
 int result=se_strtok_s_import(c);if(result)return result;
 platform_tokens[index][3]=c->r[0];platform_tokens[index][4]=se_load(c,platform_tokens[index][2],8);if(c->error)return c->error;++platform_token_count;return 0;
}'''
 driver=driver.replace('/* PLATFORM_EXTRA_INCLUDES */',includes)
 driver=driver.replace('/* PLATFORM_EXTRA_INITIALIZE */','if(n>4){platform_query_count=platform_token_count=platform_time_count=platform_random_count=platform_system_count=platform_module_count=0;platform_kernel=(SeKernelModule64){&win,0};platform_random.value=1;memset(platform_queries,0,sizeof(platform_queries));memset(platform_tokens,0,sizeof(platform_tokens));memset(platform_times,0,sizeof(platform_times));memset(platform_random_calls,0,sizeof(platform_random_calls));memset(platform_modules,0,sizeof(platform_modules));memset(platform_system_destinations,0,sizeof(platform_system_destinations));memset(platform_system_outputs,0,sizeof(platform_system_outputs));if(mkdir("./Game",0700)&&errno!=EEXIST)abort();if(mkdir("./Game/Data",0700)&&errno!=EEXIST)abort();}')
 output='if(fwrite(&platform_query_count,8,1,output)!=1)return 5;for(unsigned i=0;i<16;++i)if(fwrite(platform_queries[i].path,1,260,output)!=260||fwrite(&platform_queries[i].result,4,1,output)!=1||fwrite(&platform_queries[i].error,4,1,output)!=1)return 5;if(fwrite(&platform_token_count,8,1,output)!=1||fwrite(platform_tokens,8,128*5,output)!=128*5||fwrite(&platform_time_count,8,1,output)!=1||fwrite(platform_times,8,8*2,output)!=8*2||fwrite(&platform_random_count,8,1,output)!=1||fwrite(platform_random_calls,4,128*4,output)!=128*4)return 5;{uint64_t final_random_state=platform_random.value;if(fwrite(&final_random_state,8,1,output)!=1)return 5;}if(fwrite(&platform_system_count,8,1,output)!=1)return 5;for(unsigned i=0;i<8;++i)if(fwrite(&platform_system_destinations[i],8,1,output)!=1||fwrite(platform_system_outputs[i],1,48,output)!=48)return 5;'
 output+='if(fwrite(&platform_module_count,8,1,output)!=1||fwrite(platform_modules,8,16*4,output)!=16*4)return 5;{uint64_t references=platform_kernel.acquired;if(fwrite(&references,8,1,output)!=1)return 5;}'
 return driver.replace('/* PLATFORM_EXTRA_OUTPUT */',output)
def finalize_driver(directory):
 previous.finalize_driver(directory)
 p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),original_file_attribute_calls=ATTRIBUTE_CALLS,original_token_calls=TOKEN_CALLS,original_stack_memsets=STACK_CLEARS,original_wall_time_calls=WALL_TIME_CALLS,original_random_calls=RANDOM_CALLS,original_system_info_calls=SYSTEM_INFO_CALLS,original_logical_processor_information_calls=LOGICAL_PROCESSOR_CALLS,original_resident_module_calls=MODULE_LOAD_CALLS,original_export_lookups=PROC_LOOKUPS,resident_module_scope='native kernel compatibility provider and bounded existing export table, no Windows PE DLL loader',system_info_profile=f'declared guest AMD64,{LOGICAL_PROCESSORS} logical processors/{(1<<LOGICAL_PROCESSORS)-1:#x},4096-byte pages,65536-byte reserve granularity; not physical host CPU architecture',logical_processor_info_profile=f'{LOGICAL_PROCESSORS} logical processors, one core per processor, one NUMA node, one package, no cache descriptors',wall_time_profile_seconds=WALL_TIME,wall_time_profile_note='injected declared cold profile, actual live POSIX clock tested separately',file_attribute_fixture='owned Game/Data; source GOG data and root NullStream absence independently verified; per-call path/result/error compared',class_registration_executed=False);p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global ATTRIBUTE_CALLS,TOKEN_CALLS,STACK_CLEARS,WALL_TIME_CALLS,RANDOM_CALLS,SYSTEM_INFO_CALLS,MODULE_LOAD_CALLS,PROC_LOOKUPS
  super().__init__(im,uc,bindings,functions);self.platform_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in('GetFileAttributesExA','strtok_s','_time64','srand','rand','GetSystemInfo','LoadLibraryW','FreeLibrary')};ATTRIBUTE_CALLS=[];TOKEN_CALLS=[];STACK_CLEARS=[];WALL_TIME_CALLS=[];RANDOM_CALLS=[];SYSTEM_INFO_CALLS=[];MODULE_LOAD_CALLS=[];PROC_LOOKUPS=[];self.attribute_calls=ATTRIBUTE_CALLS;self.token_calls=TOKEN_CALLS;self.stack_clears=STACK_CLEARS;self.wall_time_calls=WALL_TIME_CALLS;self.random_calls=RANDOM_CALLS;self.random_state=1;self.system_info_calls=SYSTEM_INFO_CALLS;self.module_load_calls=MODULE_LOAD_CALLS;self.proc_lookups=PROC_LOOKUPS;self.kernel_references=0
  self.platform_cs={};self.platform_cs_calls=[]
 def dispatch_lines(self):
  methods={'GetFileAttributesExA':'fixture_platform_attributes','strtok_s':'fixture_platform_token','_time64':'fixture_platform_time','GetSystemInfo':'fixture_platform_system'}
  result=super().dispatch_lines()
  for a,name in self.platform_imports.items():
   if name in('srand','rand'):call=f'fixture_platform_random(c,{int(name=="srand")});'
   elif name in('LoadLibraryW','FreeLibrary'):call=f'fixture_platform_module(c,{int(name=="FreeLibrary")});'
   else:call=f'{methods[name]}(c);'
   result.append(f'case {constant(a)}:return {call}')
  return result
 def hook(self,address):
  self.finish_division();self.finish_fp();u=self.uc
  sync=self.win_imports.get(address);section=u.reg_read(ux.UC_X86_REG_RCX)
  if sync=='InitializeCriticalSectionAndSpinCount'and section!=self.cs:
   spin=u.reg_read(ux.UC_X86_REG_RDX)&0xffffffff
   if section&7 or section in self.platform_cs or section in self.heap_cs or len(self.platform_cs)>=64:raise AssertionError('original additional CS alignment/duplicate/capacity')
   self.move_span(section,40,True);u.mem_write(section,bytes(40));self.write(section+8,0xffffffff,4);self.write(section+32,spin&0x7fffffff,8);self.platform_cs[section]=0
   self.platform_cs_calls.append({'name':sync,'address':hex(section),'spin':spin});self.service_hits.add(sync);self.ret(1);return True
  if sync in('EnterCriticalSection','LeaveCriticalSection','TryEnterCriticalSection')and section in self.platform_cs:
   depth=self.platform_cs[section]+(-1 if sync=='LeaveCriticalSection'else 1)
   if depth<0:raise AssertionError('original unmatched additional CS leave')
   self.platform_cs[section]=depth;self.write(section+8,depth-1 if depth else 0xffffffff,4);self.write(section+12,depth,4);self.write(section+16,self.fixture_thread_id if depth else 0,8)
   self.platform_cs_calls.append({'name':sync,'address':hex(section),'depth':depth});self.service_hits.add(sync);self.ret(int(sync=='TryEnterCriticalSection'));return True
  if self.win_imports.get(address)=='GetProcAddress':
   module=u.reg_read(ux.UC_X86_REG_RCX);pointer=u.reg_read(ux.UC_X86_REG_RDX)
   if module!=MODULE:raise AssertionError('original export lookup outside resident native kernel provider')
   name=self.string(pointer)if pointer>65535 else f'ordinal:{pointer}';result=EXPORTS.get(name,0)
   if not result:u.mem_write(TEB+0x68,struct.pack('<I',127))
   self.proc_lookups.append({'name':name,'result':hex(result)});self.service_hits.add('GetProcAddress');self.ret(result);return True
  if address in self.memset_imports:
   dest=u.reg_read(ux.UC_X86_REG_RCX);length=u.reg_read(ux.UC_X86_REG_R8);value=u.reg_read(ux.UC_X86_REG_RDX)&255
   if STACK<=dest and length<=16384 and dest-STACK<=16384-length:
    if len(STACK_CLEARS)==256:raise AssertionError('bounded original stack memset trace')
    self.move_span(dest,length,True)
    if length:u.mem_write(dest,bytes([value])*length)
    STACK_CLEARS.append({'destination':hex(dest),'bytes':length,'value':value});self.service_hits.add('memset');self.ret(dest);return True
  name=self.platform_imports.get(address)
  if name is None:return super().hook(address)
  if name in('LoadLibraryW','FreeLibrary'):
   if len(self.module_load_calls)==16:raise AssertionError('bounded resident module calls')
   argument=u.reg_read(ux.UC_X86_REG_RCX);release=name=='FreeLibrary'
   if release:
    if argument!=MODULE or not self.kernel_references:raise AssertionError('original unmatched resident module release')
    self.kernel_references-=1;result=1
   else:
    if not argument or self.string(argument,True).lower()not in('kernel32.dll','kernel32','kernelbase.dll','api-ms-win-core-synch-l1-2-0.dll'):raise AssertionError('original module needs implementation beyond resident kernel provider')
    self.kernel_references+=1;result=MODULE
   self.module_load_calls.append({'release':release,'argument':hex(argument),'result':hex(result),'references':self.kernel_references});self.service_hits.add(name);self.ret(result);return True
  if name=='GetSystemInfo':
   out=u.reg_read(ux.UC_X86_REG_RCX)
   if len(self.system_info_calls)==8:raise AssertionError('bounded original system info calls')
   self.move_span(out,48,True);data=struct.pack('<HHIQQQIIIHH',9,0,4096,0x10000,0x7ffffffeffff,(1<<LOGICAL_PROCESSORS)-1,LOGICAL_PROCESSORS,8664,65536,6,0x0603)
   u.mem_write(out,data);self.system_info_calls.append({'destination':hex(out),'bytes_hex':data.hex()});self.service_hits.add(name);self.ret(0);return True
  if name in('srand','rand'):
   if len(self.random_calls)==128:raise AssertionError('bounded original random calls')
   seed=u.reg_read(ux.UC_X86_REG_RCX)&0xffffffff if name=='srand'else 0
   self.random_state=seed if name=='srand'else(self.random_state*214013+2531011)&0xffffffff
   result=0 if name=='srand'else(self.random_state>>16)&32767
   self.random_calls.append({'name':name,'seed':seed,'state':self.random_state,'result':result});self.service_hits.add(name);self.ret(result);return True
  if name=='_time64':
   out=u.reg_read(ux.UC_X86_REG_RCX)
   if len(self.wall_time_calls)==8:raise AssertionError('bounded original wall clock calls')
   if out:self.move_span(out,8,True);u.mem_write(out,struct.pack('<Q',WALL_TIME))
   self.wall_time_calls.append({'destination':hex(out),'result':WALL_TIME});self.service_hits.add(name);self.ret(WALL_TIME);return True
  if name=='GetFileAttributesExA':
   path=self.bytestring(u.reg_read(ux.UC_X86_REG_RCX));level=u.reg_read(ux.UC_X86_REG_RDX)&0xffffffff
   if path not in MISSING or level or len(self.attribute_calls)==16:raise AssertionError(f'original attribute query outside verified source-absence profile: {path!r}, level={level}')
   u.mem_write(TEB+0x68,struct.pack('<I',2));self.attribute_calls.append({'path':path.decode('ascii'),'result':0,'last_error':2});self.service_hits.add(name);self.ret(0);return True
  source,delimiters,context=[u.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8)]
  if not delimiters or not context or len(self.token_calls)==128:raise AssertionError('original tokenizer invalid-parameter/bounded-call profile')
  self.move_span(context,8,True);start=source or self.read(context)
  if not start:raise AssertionError('original tokenizer NULL source and NULL context value')
  raw=self.bytestring(start);separator_bytes=self.bytestring(delimiters);seps=set(separator_bytes)
  if len(raw)>=1048576 or len(separator_bytes)>=260:raise AssertionError('original tokenizer bounded byte strings')
  first=0
  while first<len(raw)and raw[first]in seps:first+=1
  end=first
  while end<len(raw)and raw[end]not in seps:end+=1
  result=start+first if first<len(raw)else 0;resume=start+end+(end<len(raw))
  if end<len(raw):self.move_span(start+end,1,True);u.mem_write(start+end,b'\0')
  u.mem_write(context,struct.pack('<Q',resume));self.token_calls.append({'source':hex(source),'delimiters':hex(delimiters),'context':hex(context),'result':hex(result),'resume':hex(resume)});self.service_hits.add(name);self.ret(result);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8+16*268+8+128*40+8+8*16+8+128*16+8+8+8*56+8+16*32+8
  data=struct.pack('<Q',len(self.attribute_calls))
  for i in range(16):
   if i<len(self.attribute_calls):d=self.attribute_calls[i];data+=d['path'].encode('ascii').ljust(260,b'\0')+struct.pack('<II',d['result'],d['last_error'])
   else:data+=bytes(268)
  data+=struct.pack('<Q',len(self.token_calls))
  for i in range(128):
   if i<len(self.token_calls):d=self.token_calls[i];data+=struct.pack('<5Q',*(int(d[k],16)for k in('source','delimiters','context','result','resume')))
   else:data+=bytes(40)
  data+=struct.pack('<Q',len(self.wall_time_calls))
  for i in range(8):
   if i<len(self.wall_time_calls):d=self.wall_time_calls[i];data+=struct.pack('<2Q',int(d['destination'],16),d['result'])
   else:data+=bytes(16)
  data+=struct.pack('<Q',len(self.random_calls))
  for i in range(128):
   if i<len(self.random_calls):d=self.random_calls[i];data+=struct.pack('<4I',int(d['name']=='rand'),d['seed'],d['state'],d['result'])
   else:data+=bytes(16)
  data+=struct.pack('<QQ',self.random_state,len(self.system_info_calls))
  for i in range(8):
   if i<len(self.system_info_calls):d=self.system_info_calls[i];data+=struct.pack('<Q',int(d['destination'],16))+bytes.fromhex(d['bytes_hex'])
   else:data+=bytes(56)
  data+=struct.pack('<Q',len(self.module_load_calls))
  for i in range(16):
   if i<len(self.module_load_calls):d=self.module_load_calls[i];data+=struct.pack('<4Q',int(d['release']),int(d['argument'],16),int(d['result'],16),d['references'])
   else:data+=bytes(32)
  return parent+data+struct.pack('<Q',self.kernel_references)
