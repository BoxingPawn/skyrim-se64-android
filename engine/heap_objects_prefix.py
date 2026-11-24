#!/usr/bin/env python3
"""Original heap constructor performs its first two native-backed allocations.

Stop before the next original virtual-heap object constructor, not fake boot.
"""
import argparse,json,struct
from pathlib import Path
from lift import constant
import memory_status_prefix as previous
import string_pool_prefix as pool
import tls_cpp_prefix as tls
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x140ccfb00
HEAP=0x800000000
HEAP_SIZE=4096
TAIL=16+32+HEAP_SIZE
support_files=previous.support_files+('heap64.h',)
STOP_DESCRIPTION='explicit SE_TARGET before original virtual-heap constructor after two real native-backed CRT allocations'
FRONTIER_DESCRIPTION='fourth C++ active/incomplete; virtual reservation/commit, remaining heap construction and first interned string open'
extend=previous.extend
prepare_image=previous.prepare_image

def driver_extra(driver):
    driver=driver.replace('/* EXTRA_INCLUDES */','#include "heap64.h"\nstatic _Thread_local SeHeap heap;\nstatic _Thread_local int heap_ready;\n/* EXTRA_INCLUDES */')
    driver=driver.replace('/* EXTRA_INITIALIZE */',f'''if(n>4){{
        if(heap_ready)se_heap_destroy(&heap);
        if(se_heap_attach(c,&heap,{constant(HEAP)},{HEAP_SIZE}))abort();heap_ready=1;
    }}
    /* EXTRA_INITIALIZE */''')
    driver=driver.replace('/* EXTRA_OUTPUT */',f'''{{
        uint8_t snapshot[{HEAP_SIZE}]={{0}};uint64_t description[6]={{se_heap_allocations(&heap),heap.cursor,0,0,0,0}};
        if(description[0]!=2)abort();
        for(size_t i=heap.base_count,j=0;i<heap.count;++i){{if(!heap.owned[i])continue;SeRegion *p=&heap.regions[i];
            description[2+2*j]=p->base;description[3+2*j]=p->size;
            if(p->base<heap.base||p->size>{HEAP_SIZE}||p->base-heap.base>{HEAP_SIZE}-p->size)abort();
            memcpy(snapshot+(p->base-heap.base),p->data,p->size);++j;
        }}
        if(fwrite(description,1,sizeof(description),output)!=sizeof(description)||fwrite(snapshot,1,sizeof(snapshot),output)!=sizeof(snapshot))return 5;
    }}
    /* EXTRA_OUTPUT */''')
    driver=driver.replace('/* EXTRA_FINALIZE */','if(heap_ready)se_heap_destroy(&heap);heap_ready=0;\n/* EXTRA_FINALIZE */')
    return previous.driver_extra(driver)

class Oracle(previous.Oracle):
    tail_size=previous.Oracle.tail_size+TAIL
    additional_memory=previous.Oracle.additional_memory+((HEAP,HEAP+HEAP_SIZE),)
    def __init__(self,im,uc,bindings,functions):
        super().__init__(im,uc,bindings,functions)
        self.malloc={int(b['thunk'],16)for b in bindings if b['name']=='malloc'}
        uc.mem_map(HEAP,HEAP_SIZE)
    def setup(self):
        super().setup();self.allocations=[];self.uc.mem_write(HEAP,bytes(HEAP_SIZE))
    def dispatch_lines(self):
        return super().dispatch_lines()+[f'case {constant(a)}:return se_heap_malloc_import(c,&crt,&heap);'for a in self.malloc]
    def hook(self,address):
        from unicorn import x86_const as ux
        u=self.uc
        if address in self.memset_imports and u.reg_read(ux.UC_X86_REG_RCX)==previous.CTX+0x18:
            if u.reg_read(ux.UC_X86_REG_R8)!=0x3f8 or u.reg_read(ux.UC_X86_REG_RDX):raise AssertionError('original heap zeroing changed')
            self.uc.mem_write(previous.CTX+0x18,bytes(0x3f8));self.service_hits.add('memset');self.ret(previous.CTX+0x18);return True
        if address in self.malloc:
            sizes=(24,688);addresses=(HEAP,HEAP+32);n=len(self.allocations)
            if n>=2 or u.reg_read(ux.UC_X86_REG_RCX)!=sizes[n]:raise AssertionError('original heap allocation sequence changed')
            self.allocations.append((addresses[n],sizes[n]));self.service_hits.add('malloc');self.ret(addresses[n]);return True
        return super().hook(address)
    def tail(self):
        if len(self.allocations)!=2:raise AssertionError('original heap allocations not executed')
        return struct.pack('<6Q',2,720,*[x for pair in self.allocations for x in pair])+bytes(self.uc.mem_read(HEAP,HEAP_SIZE))+super().tail()

if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=256)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':
        prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='heap_objects_prefix',entry_only=True)
        file=a.directory/'oracle.json';d=json.loads(file.read_text());d.update(static_tls=tls.DESCRIPTOR,static_tls_bytes_compared=tls.TLS_SIZE,pool_bytes_compared=pool.POOL_SIZE,lock_bytes_compared=pool.LOCK_SIZE,heap_context_bytes_compared=0x480,native_allocations_per_entry=[24,688],guest_heap_snapshot_bytes=HEAP_SIZE,memory_status_profiles=8)
        file.write_text(json.dumps(d,indent=2)+'\n')
    else:check(a.directory,a.actual,a.output)
