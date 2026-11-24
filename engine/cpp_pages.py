#!/usr/bin/env python3
"""Consecutive original callbacks plus full observed writable-image pages.

Pages are discovered from original CPU and modeled service output writes
within writable PE sections.
Their complete original contents are reset and compared; unknown code, imports,
non-writable image writes and new per-profile footprints still fail explicitly.
"""
import argparse,importlib,json
from pathlib import Path
import unicorn
from lift import constant
from unicorn import x86_const as ux
import cpp_batch as previous
from crt_initializers import RESUME
from string_pool_prefix import CTOR
BASE,SIZE=previous.BASE,previous.SIZE
PAGE=4096
MAX_PAGES=8192
API_OUTPUT_SIZES={'InitializeCriticalSection':40,'InitializeCriticalSectionAndSpinCount':40,
                  'EnterCriticalSection':40,'LeaveCriticalSection':40,
                  'InitializeSListHead':16,'InitializeConditionVariable':8,'GlobalMemoryStatusEx':64,
                  'QueryPerformanceCounter':8,'QueryPerformanceFrequency':8}
STATIC_LAYOUT=None
BOUNDARY=None
instruction_budget=32000000
support_files=previous.support_files
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION=previous.FRONTIER_DESCRIPTION
prepare_image=previous.prepare_image
def extend(im,functions):
    global BOUNDARY
    roots=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return roots

def driver_extra(driver):
    # Parent stages consume the ordinary insertion markers. Reserve our own
    # trailing markers first so pages are emitted AFTER the entire parent tail.
    for marker in ('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
        old='/* '+marker+' */'
        if driver.count(old)!=1:raise AssertionError('missing unique driver insertion marker: '+marker)
        driver=driver.replace(old,old+'\n/* CPP_PAGES_'+marker+' */')
    driver=previous.driver_extra(driver)
    driver=driver.replace('/* CPP_PAGES_EXTRA_INCLUDES */','static const uint64_t static_pages[]={/* STATIC_IMAGE_PAGES */};\nstatic uint8_t *static_original;')
    driver=driver.replace('/* CPP_PAGES_EXTRA_INITIALIZE */',f'''if(n>4){{
        size_t total=sizeof(static_pages)/sizeof(static_pages[0])*{PAGE};
        int first=static_original==NULL;
        if(first){{static_original=malloc(total);if(!static_original)abort();}}
        for(size_t i=0;i<sizeof(static_pages)/sizeof(static_pages[0]);++i){{
            uint8_t *data=se_ptr(c,static_pages[i],{PAGE},1);if(!data)abort();
            if(first)memcpy(static_original+i*{PAGE},data,{PAGE});
            else memcpy(data,static_original+i*{PAGE},{PAGE});
        }}
    }}''')
    driver=driver.replace('/* CPP_PAGES_EXTRA_OUTPUT */',f'''for(size_t i=0;i<sizeof(static_pages)/sizeof(static_pages[0]);++i){{
        uint8_t *data=se_ptr(&c,static_pages[i],{PAGE},0);if(!data)return 5;
        if(fwrite(data,1,{PAGE},output)!={PAGE})return 5;
    }}''')
    if driver.count('/* STATIC_IMAGE_PAGES */')!=1:raise AssertionError('static page declarations missing')
    return driver.replace('free(bytes);fclose(input);','free(static_original);static_original=NULL;free(bytes);fclose(input);')

def finalize_driver(directory):
    previous.finalize_driver(directory)
    if not STATIC_LAYOUT:raise AssertionError('no original writable image pages observed')
    path=directory/'driver.c';path.write_text(path.read_text().replace('/* STATIC_IMAGE_PAGES */',','.join(constant(a)for a in STATIC_LAYOUT)))
    (directory/'original-static-pages.json').write_text(json.dumps(list(map(hex,STATIC_LAYOUT)),indent=2)+'\n')

class Oracle(previous.Oracle):
    def __init__(self,im,uc,bindings,functions):
        global STATIC_LAYOUT
        STATIC_LAYOUT=None
        super().__init__(im,uc,bindings,functions)
        self.image_base=im.base;self.pristine=bytes(uc.mem_read(im.base,len(im.data)))
        self.writable=[(im.base+s.VirtualAddress,im.base+s.VirtualAddress+max(s.Misc_VirtualSize,s.SizeOfRawData))for s in im.pe.sections if s.Characteristics&0x80000000]
        self.service_names={int(b['thunk'],16):b['name']for b in bindings}
        self.observation_entries={RESUME,CTOR}|self.vtable_candidates
        self.static_touched=set()
        uc.hook_add(unicorn.UC_HOOK_MEM_WRITE,self.static_write)
    def setup(self):
        super().setup()
        # A previous profile may have changed bytes outside the old field list.
        # Reset whole observed pages from the immutable prepared PE image.
        for a in self.static_touched:self.uc.mem_write(a,self.pristine[a-self.image_base:a-self.image_base+PAGE])
        self.static_touched=set()
    def static_write(self,_uc,_kind,address,size,_value,_data):
        if not self.image_base<=address<self.image_base+len(self.pristine):return
        if not any(lo<=address and address+size<=hi for lo,hi in self.writable):raise AssertionError(f'original write outside writable image section: {address:#x}+{size}')
        for a in range(address&~(PAGE-1),((address+size-1)&~(PAGE-1))+1,PAGE):
            if a+PAGE>self.image_base+len(self.pristine):raise AssertionError('partial final image page requires implementation')
            if a not in self.static_touched:
                if len(self.static_touched)>=MAX_PAGES:raise AssertionError(f'bounded writable-image page budget at {address:#x}+{size:#x}')
                self.static_touched.add(a)
    def serialized_image_write(self,address,size):
        return self.image_base<=address and address+size<=self.image_base+len(self.pristine) and all(a in self.static_touched for a in range(address&~(PAGE-1),((address+size-1)&~(PAGE-1))+1,PAGE))
    def hook(self,address):
        # API fixtures use uc.mem_write, which does not trigger CPU hooks.
        # Include their image output ranges in the same complete page proof.
        name=self.service_names.get(address,self.win_imports.get(address));u=self.uc
        # Only these exact code entries carry fixture observations. All other
        # original instructions still execute under the core CFG/code guard.
        if name is None and address not in self.observation_entries:return False
        if name in ('memset','memcpy'):
            dest=u.reg_read(ux.UC_X86_REG_RCX);length=u.reg_read(ux.UC_X86_REG_R8)
            if length and self.image_base<=dest<self.image_base+len(self.pristine):
                self.static_write(u,0,dest,length,0,None)
                if name=='memset':
                    value=u.reg_read(ux.UC_X86_REG_RDX)&255
                    u.mem_write(dest,bytes([value])*length);self.service_hits.add(name);self.ret(dest);return True
        if name in API_OUTPUT_SIZES:
            dest=u.reg_read(ux.UC_X86_REG_RCX)
            if self.image_base<=dest<self.image_base+len(self.pristine):self.static_write(u,0,dest,API_OUTPUT_SIZES[name],0,None)
        return super().hook(address)
    def tail(self):
        global STATIC_LAYOUT
        parent=super().tail()
        if STATIC_LAYOUT is None:STATIC_LAYOUT=tuple(sorted(self.static_touched))
        if not self.static_touched.issubset(STATIC_LAYOUT):raise AssertionError('new writable-image footprint outside first-profile snapshot layout')
        self.tail_size+=len(STATIC_LAYOUT)*PAGE
        return parent+b''.join(bytes(self.uc.mem_read(a,PAGE))for a in STATIC_LAYOUT)

if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=8);a.add_argument('--callbacks',type=int,default=512);a.add_argument('--targets',type=Path)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':
        previous.CPP_COUNT=a.callbacks
        if a.targets:previous.OBSERVED_TARGETS=[int(v,0)for v in json.loads(a.targets.read_text())['targets']]
        active=importlib.import_module('cpp_pages')
        prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='cpp_pages',entry_only=True)
        file=a.directory/'oracle.json';d=json.loads(file.read_text());d.update(original_cpp_callbacks_selected=a.callbacks,original_cpp_callback_addresses=list(map(hex,previous.SELECTED)),original_static_page_addresses=list(map(hex,active.STATIC_LAYOUT)),original_static_page_bytes=PAGE,static_image_coverage='complete pages containing original CPU or modeled service output writes, within writable PE sections; not all PE memory');file.write_text(json.dumps(d,indent=2)+'\n')
    else:check(a.directory,a.actual,a.output)
