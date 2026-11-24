#!/usr/bin/env python3
"""Original entry through string-entry creator and heap memory-status query.

Independent injected status contracts are NOT original kernel32 execution.
Stops before the next actual heap-construction function.
"""
import argparse,json,struct
from pathlib import Path
from lift import constant
from win_initializers import rip_target
import string_pool_prefix as pool
import tls_cpp_prefix as tls
BASE,SIZE=pool.BASE,pool.SIZE
BOUNDARY=0x14062b0b0
STOP_DESCRIPTION='explicit SE_TARGET before original heap constructor, after actual heap guard and memory-status query'
FRONTIER_DESCRIPTION='fourth C++ still active; original heap construction/allocation and game boot open'
CTX=None
support_files=('memory_status.h',)

def snapshot(profile):
    n=profile&7
    return [13+n,0x200000000+n*0x100000000,0x100000000+n*0x10000000,
            0x400000000+n*0x100000000,0x20000000+n*0x10000000,
            0x700000000000,0x600000000000+n*0x100000000]

def extend(im,functions):
    global CTX
    roots=pool.extend(im,functions);CTX=rip_target(im,0x140cef879)
    return roots
prepare_image=pool.prepare_image

def driver_extra(driver):
    driver=driver.replace('/* EXTRA_INCLUDES */','''#include "memory_status.h"
static int fixture_memory(void *unused,SeMemorySnapshot *s){
    (void)unused;uint64_t n=fixture[1]&7;
    *s=(SeMemorySnapshot){13+(uint32_t)n,UINT64_C(0x200000000)+n*UINT64_C(0x100000000),
      UINT64_C(0x100000000)+n*UINT64_C(0x10000000),UINT64_C(0x400000000)+n*UINT64_C(0x100000000),
      UINT64_C(0x20000000)+n*UINT64_C(0x10000000),UINT64_C(0x700000000000),UINT64_C(0x600000000000)+n*UINT64_C(0x100000000)};
    return 1;
}
/* EXTRA_INCLUDES */''')
    # fixture[] is declared later by the driver; forward declaration is required.
    driver=driver.replace('#include "memory_status.h"','#include "memory_status.h"\nstatic _Thread_local uint64_t fixture[6];')
    return pool.driver_extra(driver)

class Oracle(pool.Oracle):
    def __init__(self,im,uc,bindings,functions):
        super().__init__(im,uc,bindings,functions)
        self.status={int(b['thunk'],16)for b in bindings if b['name']=='GlobalMemoryStatusEx'}
        self.extra_globals.update(range(CTX,CTX+0x480,8))
        self.extra_globals.add(rip_target(im,0x140cef872)&~7)
    def dispatch_lines(self):
        return super().dispatch_lines()+[f'case {constant(a)}:{{SeMemoryStatus p={{NULL,fixture_memory}};return se_memory_status_import(c,&p);}}'for a in self.status]
    def hook(self,address):
        if address in self.status:
            from unicorn import x86_const as ux
            a=self.uc.reg_read(ux.UC_X86_REG_RCX)
            if self.read(a,4)!=64:raise AssertionError('original memory-status length')
            # Profile comes from original cpuid fixture; prepare exposes it to stages.
            values=snapshot(self.fixture_profile)
            self.uc.mem_write(a+4,struct.pack('<I6Q',*values)+bytes(8))
            self.service_hits.add('GlobalMemoryStatusEx');self.ret(1);return True
        return super().hook(address)

if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=256)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':
        prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='memory_status_prefix',entry_only=True)
        file=a.directory/'oracle.json';d=json.loads(file.read_text());d.update(static_tls=tls.DESCRIPTOR,static_tls_bytes_compared=tls.TLS_SIZE,pool_bytes_compared=pool.POOL_SIZE,lock_bytes_compared=pool.LOCK_SIZE,heap_context_bytes_compared=0x480,memory_status_profiles=8)
        file.write_text(json.dumps(d,indent=2)+'\n')
    else:check(a.directory,a.actual,a.output)
