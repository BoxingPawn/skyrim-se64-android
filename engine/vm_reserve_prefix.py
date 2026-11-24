#!/usr/bin/env python3
"""First actual original 2-GiB VM reservation through a native mmap bridge.

Stops before the next original heap object constructor; initial 85-MiB contiguous commit.
"""
import argparse,json,struct
from pathlib import Path
from lift import constant,Function
import heap_reserve_prefix as previous
import heap_objects_prefix as heap
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x140cd0210
VM=0x900000000
VM_SIZE=0x200000000
support_files=previous.support_files+('vm64.h',)
STOP_DESCRIPTION='explicit SE_TARGET before next original heap object constructor, after real original 2-GiB MEM_RESERVE and 85-MiB commit'
FRONTIER_DESCRIPTION='bounded original reservation/initial commit; disjoint commits/decommit and first interned string/fourth C++ completion/game boot remain open'
VIRTUAL_TARGETS=(0x140cd37f0,0x140cd48b0)
def extend(im,functions):
    roots=previous.extend(im,functions)
    slots=set(struct.unpack('<16Q',im.read(0x1419a4230,128)))
    if any(a not in slots for a in VIRTUAL_TARGETS):raise ValueError('original allocation vtable changed')
    seen={f.address for f in functions};todo=list(VIRTUAL_TARGETS)
    # These allocator bodies span split unwind records. Follow their actual
    # reachable CFG under the unchanged 4-KiB/512-instruction bounds.
    while todo:
        a=todo.pop()
        if a in seen:continue
        if len(seen)>=128:raise ValueError('VM allocation closure budget')
        try:f=Function(im,a,None,max_instructions=512,allow_calls=True,allow_tail=True,allow_indirect_calls=True)
        except ValueError as error:raise ValueError(f'VM target {a:#x}: {error}')from error
        functions.append(f);seen.add(a);todo.extend(sorted(f.calls|f.tails))
    return roots
prepare_image=previous.prepare_image

def driver_extra(driver):
    driver=driver.replace('/* EXTRA_INCLUDES */','#include "vm64.h"\nstatic _Thread_local SeVm vm;\nstatic _Thread_local int vm_ready;\n/* EXTRA_INCLUDES */')
    driver=driver.replace('/* EXTRA_INITIALIZE */',f'''if(n>4){{
        if(vm_ready&&se_vm_destroy(NULL,&vm))abort();
        if(se_vm_setup(c,&vm,&heap,{constant(VM)},{constant(VM_SIZE)},UINT64_C(0x10000000)))abort();vm_ready=1;
    }}
    /* EXTRA_INITIALIZE */''')
    driver=driver.replace('/* EXTRA_OUTPUT */','''{uint64_t description[6]={vm.count,vm.cursor,vm.committed,0,0,0};
        if(vm.count!=1)abort();description[3]=vm.blocks[0].base;description[4]=vm.blocks[0].size;description[5]=vm.blocks[0].committed;
        if(fwrite(description,1,sizeof(description),output)!=sizeof(description))return 5;
        uint8_t *committed=se_ptr(&c,UINT64_C(0x900000000),4096,0);if(!committed||fwrite(committed,1,4096,output)!=4096)return 5;
    }
    /* EXTRA_OUTPUT */''')
    driver=driver.replace('/* EXTRA_FINALIZE */','if(vm_ready&&se_vm_destroy(&c,&vm))abort();vm_ready=0;\n/* EXTRA_FINALIZE */')
    return previous.driver_extra(driver)

class Oracle(previous.Oracle):
    tail_size=previous.Oracle.tail_size+48+4096
    additional_memory=previous.Oracle.additional_memory+((VM,VM+4096),)
    def __init__(self,im,uc,bindings,functions):
        super().__init__(im,uc,bindings,functions)
        self.vm_imports={int(b['thunk'],16)for b in bindings if b['name']=='VirtualAlloc'}
        uc.mem_map(VM,4096)

    def setup(self):
        super().setup();self.reserved=False;self.committed=False;self.uc.mem_write(VM,bytes(4096))
    def dispatch_lines(self):
        return super().dispatch_lines()+[f'case {constant(a)}:return se_vm_alloc_import(c,&vm);'for a in self.vm_imports]
    def hook(self,address):
        from unicorn import x86_const as ux
        u=self.uc
        if address in self.vm_imports:
            args=[u.reg_read(r)for r in (ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)]
            if args==[0,0x80000000,0x2000,4]and not self.reserved:self.reserved=True
            elif args==[VM,0x5500000,0x1000,4]and self.reserved and not self.committed:self.committed=True
            elif self.committed and args[2:]==[0x1000,4]and VM<=args[0]and 0<args[1]<=VM+0x5500000-args[0]:
                self.service_hits.add('VirtualAlloc-recommit');self.ret(args[0]&~4095);return True
            else:raise AssertionError(f'original VM call changed: {list(map(hex,args))}')
            self.service_hits.add('VirtualAlloc');self.ret(VM);return True
        if address in self.memset_imports and u.reg_read(ux.UC_X86_REG_RCX)==heap.HEAP+32+0xa8:
            if u.reg_read(ux.UC_X86_REG_R8)!=0x200 or u.reg_read(ux.UC_X86_REG_RDX):raise AssertionError('original virtual heap zeroing')
            a=u.reg_read(ux.UC_X86_REG_RCX);u.mem_write(a,bytes(0x200));self.service_hits.add('memset');self.ret(a);return True
        return super().hook(address)
    def tail(self):
        if not self.reserved or not self.committed:raise AssertionError('original reservation/commit not reached')
        return struct.pack('<6Q',1,0x80000000,0x5500000,VM,0x80000000,0x5500000)+bytes(self.uc.mem_read(VM,4096))+super().tail()

if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=256)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':
        prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='vm_reserve_prefix',entry_only=True)
        file=a.directory/'oracle.json';d=json.loads(file.read_text());d.update(native_allocations_per_entry=[24,688],original_heap_object_allocation_bytes=56,guest_heap_snapshot_bytes=heap.HEAP_SIZE,native_reserved_bytes=0x80000000,native_committed_bytes=0x5500000,validated_original_virtual_targets=list(map(hex,VIRTUAL_TARGETS)),committed_bytes_snapshot=4096,committed_bytes_note='all original prefix VM accesses confined to serialized first page; remaining native pages zero/recommit semantics tested separately')
        file.write_text(json.dumps(d,indent=2)+'\n')
    else:check(a.directory,a.actual,a.output)
