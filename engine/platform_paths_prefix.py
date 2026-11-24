#!/usr/bin/env python3
"""Continue actual platform/Havok setup through native _splitpath_s.

RegisterClassA remains the intended boundary; every earlier missing service is
an explicit stop. No class/window/render/game-boot proof is inferred.
"""
import json,struct
from unicorn import x86_const as ux
from lift import constant
import platform_memory_prefix as previous
import game_setup_prefix
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('splitpath64.h','string_search64.h')
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit SE_TARGET before original RegisterClassA after platform/Havok path setup'
FRONTIER_DESCRIPTION='bounded original platform/Havok path setup; no class/window/render/boot'
def extend(image,functions):
    global BOUNDARY
    roots=previous.extend(image,functions);BOUNDARY=game_setup_prefix.BOUNDARY;return roots

def driver_extra(driver):
    for marker in ('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
        token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* NEXT_PATH_'+marker+' */')
    driver=previous.driver_extra(driver)
    driver=driver.replace('/* NEXT_PATH_EXTRA_INCLUDES */','''#include "splitpath64.h"
#include "string_search64.h"
static uint64_t original_search_count,original_searches[512][3];
static int fixture_original_search(SeCpu*c){
 if(original_search_count==512)return c->error=SE_TARGET;uint64_t*record=original_searches[original_search_count];
 record[0]=se_winarg(c,0);record[1]=se_winarg(c,1);if(c->error)return c->error;
 int result=se_strstr_import(c);if(result)return result;record[2]=c->r[0];++original_search_count;return 0;
}
static uint64_t original_split_count,original_splits[256][10];
static int fixture_original_split(SeCpu*c){
 if(original_split_count==256)return c->error=SE_TARGET;uint64_t*record=original_splits[original_split_count];
 for(unsigned i=0;i<9;++i)record[i]=se_winarg(c,i);if(c->error)return c->error;
 int result=se_splitpath_s_import(c,&crt);if(result)return result;record[9]=c->r[0];++original_split_count;return 0;
}''')
    driver=driver.replace('/* NEXT_PATH_EXTRA_INITIALIZE */','if(n>4){original_split_count=original_search_count=0;memset(original_splits,0,sizeof(original_splits));memset(original_searches,0,sizeof(original_searches));}')
    driver=driver.replace('/* NEXT_PATH_EXTRA_OUTPUT */','if(fwrite(&original_split_count,1,8,output)!=8||fwrite(original_splits,1,sizeof(original_splits),output)!=sizeof(original_splits))return 5; if(fwrite(&original_search_count,1,8,output)!=8||fwrite(original_searches,1,sizeof(original_searches),output)!=sizeof(original_searches))return 5;')
    return driver

def finalize_driver(directory):
    previous.finalize_driver(directory)
    p=directory/'original-post-startup.json'
    if p.exists():
        data=json.loads(p.read_text());data.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),splitpath_executed=bool(SPLIT_CALLS),class_registration_executed=False);p.write_text(json.dumps(data,indent=2)+'\n')
    p=directory/'original-platform-path-calls.json';p.write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'boundary':hex(BOUNDARY),'splitpath_calls':SPLIT_CALLS,'class_registration_executed':False},indent=2)+'\n')

SPLIT_CALLS=[]
class Oracle(previous.Oracle):
    def __init__(self,image,uc,bindings,functions):
        global SPLIT_CALLS
        super().__init__(image,uc,bindings,functions);self.split_imports={int(b['thunk'],16)for b in bindings if b['name']=='_splitpath_s'};SPLIT_CALLS=[];self.split_calls=SPLIT_CALLS;self.search_imports={int(b['thunk'],16)for b in bindings if b['name']=='strstr'};self.search_calls=[]
    def dispatch_lines(self):
        return super().dispatch_lines()+[f'case {constant(a)}:return fixture_original_split(c);'for a in self.split_imports]+[f'case {constant(a)}:return fixture_original_search(c);'for a in self.search_imports]
    def hook(self,address):
        if address in self.search_imports:
            source=self.uc.reg_read(ux.UC_X86_REG_RCX);needle=self.uc.reg_read(ux.UC_X86_REG_RDX)
            if not source or not needle or len(self.search_calls)==512:raise AssertionError('bounded original strstr source/needle/calls')
            haystack=self.bytestring(source);query=self.bytestring(needle)
            if max(len(haystack),len(query))>=1048576:raise AssertionError('bounded original strstr inputs')
            offset=haystack.find(query);result=source+offset if offset>=0 else 0
            self.search_calls.append([source,needle,result]);self.service_hits.add('strstr');self.ret(result);return True
        if address not in self.split_imports:return super().hook(address)
        u=self.uc;stack=u.reg_read(ux.UC_X86_REG_RSP)
        args=[u.reg_read(r)for r in (ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)]+[self.read(stack+0x28+8*i)for i in range(5)]
        if len(self.split_calls)==256 or not args[0]:raise AssertionError('bounded original splitpath calls/valid source')
        path=self.bytestring(args[0])
        if len(path)>=4096 or any(ch>=128 for ch in path):raise AssertionError('original splitpath needs additional source/locale support')
        for i in range(4):
            if (args[1+2*i]==0)!=(args[2+2*i]==0):raise AssertionError('original splitpath invalid-handler path requires implementation')
        drive=path[:2]if len(path)>1 and path[1]==58 else b'';rest=path[len(drive):]
        slash=max(rest.rfind(b'/'),rest.rfind(b'\\'));directory=rest[:slash+1];name=rest[slash+1:];dot=name.rfind(b'.')
        parts=(drive,directory,name[:dot]if dot>=0 else name,name[dot:]if dot>=0 else b'')
        result=0
        for i,part in enumerate(parts):
            pointer,capacity=args[1+2*i:3+2*i]
            if not pointer:continue
            if capacity<=len(part):
                for j in range(4):
                    out=args[1+2*j]
                    if out:self.move_span(out,1,True);u.mem_write(out,b'\0')
                self.write(BASE+12,34,4);result=34;break
            self.move_span(pointer,len(part)+1,True);u.mem_write(pointer,part+b'\0')
        self.split_calls.append({'arguments':list(map(hex,args)),'source':path.decode('ascii'),'result':result});self.service_hits.add('_splitpath_s');self.ret(result);return True
    def tail(self):
        parent=super().tail();self.tail_size+=8+256*80;values=[len(self.split_calls)]
        for i in range(256):values.extend([int(x,16)for x in self.split_calls[i]['arguments']]+[self.split_calls[i]['result']]if i<len(self.split_calls)else[0]*10)
        data=parent+struct.pack('<'+'Q'*len(values),*values);self.tail_size+=8+512*24
        values=[len(self.search_calls)]+[x for row in self.search_calls for x in row]+[0]*((512-len(self.search_calls))*3)
        return data+struct.pack('<'+'Q'*len(values),*values)
