#!/usr/bin/env python3
"""Continue the actual original startup using the supplied real CCC contents.

Private preparation embeds original file bytes only in the private driver.
Readonly file operations are real native calls. Missing APIs or unknown files
stop; RegisterClassA remains an intended, not demonstrated, boundary.
"""
import json,struct,hashlib
from pathlib import Path
from unicorn import x86_const as ux
from lift import constant
import platform_paths_prefix as previous
import platform_services_prefix
from crt_prefix import TEB
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('file_handles64.h',)
prepare_image=previous.prepare_image
ROOT_BYTES=b''
ROOT_META=None
ROOT_PATH=None
CALLS=[]
STOP_DESCRIPTION='explicit stop before original _strlwr_s after readonly original CCC file startup; earlier missing services remain errors'
FRONTIER_DESCRIPTION='bounded original platform/readonly CCC file startup; no window/menu/boot'
def extend(image,functions):
    global BOUNDARY,ROOT_BYTES,ROOT_META,ROOT_PATH
    source=image.path.parent/'Skyrim.ccc'
    if not source.is_file():
        for cand in image.path.parent.iterdir():
            if cand.is_file() and cand.name.lower()=='skyrim.ccc':source=cand;break
    if not source.is_file():
        raise FileNotFoundError(f"Missing Skyrim.ccc next to {image.path} (required GOG 1.6.1179.0 2,035-byte file)")
    ROOT_BYTES=source.read_bytes();status=source.stat()
    if len(ROOT_BYTES)!=2035 or hashlib.sha256(ROOT_BYTES).hexdigest()!='abdbd029c2aaf1c401c7537ae8bd9201258eb68a36f0513253c54d7c0e244a3b':raise ValueError('original GOG CCC fixture changed')
    ROOT_META={'mode':status.st_mode&0o777,'atime_ns':status.st_atime_ns,'mtime_ns':status.st_mtime_ns,'bytes':len(ROOT_BYTES),'sha256':hashlib.sha256(ROOT_BYTES).hexdigest()}
    ROOT_PATH=platform_services_prefix.MISSING[1].replace(b'NullStream',b'Skyrim.ccc')
    roots=previous.extend(image,functions)
    imports=[e for d in image.pe.DIRECTORY_ENTRY_IMPORT for e in d.imports];indices=[i for i,e in enumerate(imports)if e.name==b'_strlwr_s']
    if len(indices)!=1:raise ValueError('single original _strlwr_s boundary required')
    BOUNDARY=0x7001000000+16*indices[0];return roots

def driver_extra(driver):
    for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT','EXTRA_FINALIZE'):
        token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* FILE_'+marker+' */')
    driver=previous.driver_extra(driver)
    contents=','.join(str(v)for v in ROOT_BYTES)
    includes='''#include "file_handles64.h"
static SeFile64 native_files;static int native_files_ready,native_ccc_ready;
static uint64_t original_file_call_count,original_file_calls[128][11];
static const uint8_t original_ccc[]={'''+contents+'''};
static int fixture_file_call(SeCpu*c,unsigned operation){
 if(original_file_call_count==128)return c->error=SE_TARGET;uint64_t*row=original_file_calls[original_file_call_count];row[0]=operation;row[1]=operation==0?7:operation==1?2:operation==2?5:1;
 for(unsigned i=0;i<row[1];++i)row[4+i]=se_winarg(c,i);if(c->error)return c->error;
 int result=operation==0?se_create_file_a_import(c,&native_files):operation==1?se_get_file_size_ex_import(c,&native_files):operation==2?se_read_file_import(c,&native_files):se_file_close_handle_import(c,&native_files);
 if(result)return result;row[2]=c->r[0];row[3]=c->last_error;++original_file_call_count;return 0;
}'''
    driver=driver.replace('/* FILE_EXTRA_INCLUDES */',includes)
    times=[divmod(ROOT_META[key],1000000000)for key in('atime_ns','mtime_ns')]
    initialize=f'''if(n>4){{
 if(native_files_ready)se_file64_destroy(&native_files);if(se_file64_setup(&native_files,&platform_folders))abort();native_files_ready=1;original_file_call_count=0;memset(original_file_calls,0,sizeof(original_file_calls));
 if(!native_ccc_ready){{int fd=open("./Game/Skyrim.ccc",O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);if(fd<0)abort();size_t off=0;while(off<sizeof(original_ccc)){{ssize_t done=write(fd,original_ccc+off,sizeof(original_ccc)-off);if(done<0&&errno==EINTR)continue;if(done<=0)abort();off+=(size_t)done;}}
 const struct timespec times[2]={{{{{times[0][0]},{times[0][1]}}},{{{times[1][0]},{times[1][1]}}}}};if(fchmod(fd,{ROOT_META['mode']})||futimens(fd,times)||close(fd))abort();native_ccc_ready=1;}}
}}'''
    driver=driver.replace('/* FILE_EXTRA_INITIALIZE */',initialize)
    driver=driver.replace('/* FILE_EXTRA_OUTPUT */','''if(fwrite(&original_file_call_count,1,8,output)!=8||fwrite(original_file_calls,1,sizeof(original_file_calls),output)!=sizeof(original_file_calls))return 5;
 {uint64_t state[66]={native_files.sequence,native_files.count};for(unsigned i=0;i<native_files.count;++i){off_t position=lseek(native_files.files[i].fd,0,SEEK_CUR);if(position<0)return 5;state[2+i*2]=native_files.files[i].token;state[3+i*2]=(uint64_t)position;}if(fwrite(state,1,sizeof(state),output)!=sizeof(state))return 5;}
 {uint8_t content[sizeof(original_ccc)];int fd=open("./Game/Skyrim.ccc",O_RDONLY|O_NOFOLLOW|O_CLOEXEC);if(fd<0)return 5;size_t off=0;while(off<sizeof(content)){ssize_t got=read(fd,content+off,sizeof(content)-off);if(got<0&&errno==EINTR)continue;if(got<=0){close(fd);return 5;}off+=(size_t)got;}uint8_t extra;if(read(fd,&extra,1)!=0||close(fd)||memcmp(content,original_ccc,sizeof(content)))return 5;if(fwrite(content,1,sizeof(content),output)!=sizeof(content))return 5;}''')
    driver=driver.replace('/* FILE_EXTRA_FINALIZE */','if(native_files_ready)se_file64_destroy(&native_files);native_files_ready=0;')
    return driver

def finalize_driver(directory):
    previous.finalize_driver(directory)
    (directory/'original-readonly-file-services.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'boundary':hex(BOUNDARY),'root_CCC':ROOT_META,'file_calls':CALLS,'native_file_contents_compared':True,'class_registration_executed':False},indent=2)+'\n')

class Oracle(previous.Oracle):
    def __init__(self,image,uc,bindings,functions):
        global CALLS
        super().__init__(image,uc,bindings,functions);self.file_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in('CreateFileA','GetFileSizeEx','ReadFile','CloseHandle')};CALLS=[];self.file_calls=CALLS;self.file_sequence=0;self.open_files={}
    def dispatch_lines(self):
        result=super().dispatch_lines();codes={'CreateFileA':0,'GetFileSizeEx':1,'ReadFile':2,'CloseHandle':3}
        for address,name in self.file_imports.items():
            prefix=f'case {constant(address)}:'
            if name=='CloseHandle':
                matches=[i for i,line in enumerate(result)if line.startswith(prefix)]
                if len(matches)!=1:raise AssertionError('single native nonfile CloseHandle provider required')
                i=matches[0];result[i]=prefix+'if(se_winarg(c,0)>=SE_FILE64_BASE&&se_winarg(c,0)<=SE_FILE64_BASE+UINT32_MAX)return fixture_file_call(c,3);'+result[i][len(prefix):]
            else:result.append(prefix+f'return fixture_file_call(c,{codes[name]});')
        return result
    def hook(self,address):
        self.finish_division();self.finish_fp();u=self.uc
        if self.platform_imports.get(address)=='GetFileAttributesExA'and self.bytestring(u.reg_read(ux.UC_X86_REG_RCX))==ROOT_PATH:
            if u.reg_read(ux.UC_X86_REG_RDX)&0xffffffff or len(self.attribute_calls)==16:raise AssertionError('bounded root CCC attribute query')
            if any(position for position in self.open_files.values()):raise AssertionError('CCC attributes after reads require explicit native atime profile')
            output=u.reg_read(ux.UC_X86_REG_R8);self.move_span(output,36,True);epoch=116444736000000000
            metadata=struct.pack('<IQQQII',128 if ROOT_META['mode']&0o222 else 1,0,epoch+ROOT_META['atime_ns']//100,epoch+ROOT_META['mtime_ns']//100,0,len(ROOT_BYTES));u.mem_write(output,metadata)
            error=self.read(TEB+0x68,4);self.attribute_calls.append({'path':ROOT_PATH.decode('ascii'),'result':1,'last_error':error});self.service_hits.add('GetFileAttributesExA');self.ret(1);return True
        name=self.file_imports.get(address)
        if name is None:return super().hook(address)
        token=u.reg_read(ux.UC_X86_REG_RCX)
        if name=='CloseHandle'and not 0x7900000000<=token<=0x79ffffffff:return super().hook(address)
        count={'CreateFileA':7,'GetFileSizeEx':2,'ReadFile':5,'CloseHandle':1}[name];stack=u.reg_read(ux.UC_X86_REG_RSP)
        args=[u.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)][:min(count,4)]+[self.read(stack+0x28+8*i)for i in range(max(0,count-4))]
        if len(self.file_calls)==128:raise AssertionError('bounded original file call trace')
        if name=='CreateFileA':
            if self.bytestring(args[0])!=ROOT_PATH or(args[1]&0xffffffff,args[2]&0xffffffff,args[4]&0xffffffff)!=(0x80000000,1,3)or args[3]or args[6]or args[5]&0xffffffff&~0x08000080:raise AssertionError('original native readonly file profile needs implementation')
            if len(self.open_files)==32:raise AssertionError('bounded original file handles')
            self.file_sequence+=1;result=0x7900000000+self.file_sequence;self.open_files[result]=0;self.write(TEB+0x68,0,4)
        else:
            if token not in self.open_files:raise AssertionError('original invalid file handle needs modeled native failure')
            if name=='GetFileSizeEx':self.move_span(args[1],8,True);self.write(args[1],len(ROOT_BYTES));result=1
            elif name=='ReadFile':
                if not args[3]or args[4]:raise AssertionError('original async/NULL-count file read needs implementation')
                requested=args[2]&0xffffffff;self.move_span(args[3],4,True);self.move_span(args[1],requested,True)
                offset=self.open_files[token];data=ROOT_BYTES[offset:offset+requested]
                if data:u.mem_write(args[1],data)
                self.write(args[3],len(data),4);self.open_files[token]+=len(data);result=1
            else:del self.open_files[token];result=1
        error=self.read(TEB+0x68,4);self.file_calls.append({'operation':name,'arguments':list(map(hex,args)),'result':hex(result),'last_error':error});self.service_hits.add(name);self.ret(result);return True
    def tail(self):
        parent=super().tail();self.tail_size+=8+128*88+66*8+len(ROOT_BYTES);values=[len(self.file_calls)]
        for i in range(128):
            if i<len(self.file_calls):
                call=self.file_calls[i];args=[int(x,16)for x in call['arguments']];values.extend([{'CreateFileA':0,'GetFileSizeEx':1,'ReadFile':2,'CloseHandle':3}[call['operation']],len(args),int(call['result'],16),call['last_error']]+args+[0]*(7-len(args)))
            else:values.extend([0]*11)
        state=[self.file_sequence,len(self.open_files)]+[x for row in self.open_files.items()for x in row]+[0]*(2*(32-len(self.open_files)))
        return parent+struct.pack('<'+'Q'*len(values),*values)+struct.pack('<66Q',*state)+ROOT_BYTES
