#!/usr/bin/env python3
"""Original remaining heap constructors, bounded native VM contracts.

Each reservation serializes its descriptors and first 64-KiB access window.
All original VM reads/writes are checked against commit and their touched
64-KiB windows are serialized in full, including allocation end markers.
"""
import argparse,json,struct
from pathlib import Path
import unicorn
from unicorn import x86_const as ux
from lift import constant,Function
from win_initializers import rip_target
import vm_reserve_prefix as vm_prefix
import heap_reserve_prefix as locks
import heap_objects_prefix as heap
BASE,SIZE=locks.BASE,locks.SIZE
BOUNDARY=0x14062abf0
VM=vm_prefix.VM
VM_SIZE=vm_prefix.VM_SIZE
WINDOW=65536
MAX_VM=16
MAX_SPANS=64
SPAN_WORDS=MAX_VM*(1+2*MAX_SPANS)
instruction_budget=1000000
DESC_WORDS=3+3*MAX_VM
SNAPSHOT_LAYOUT=None
NEEDED_TARGETS=set()
support_files=vm_prefix.support_files
STOP_DESCRIPTION='explicit SE_TARGET before original heap post-construction setup'
FRONTIER_DESCRIPTION='heap construction prefix only; full memory backend, first interned string/fourth C++ completion/game boot open'
STATIC_HEAP=None
STATIC_HEAP_SIZE=0x1268
def extend(im,functions):
    global STATIC_HEAP
    roots=vm_prefix.extend(im,functions);STATIC_HEAP=rip_target(im,0x140cc5979)
    ctor=rip_target(im,0x140cd105a)
    if ctor!=0x140cd2210:raise ValueError('original static heap array constructor changed')
    slots=struct.unpack('<16Q',im.read(rip_target(im,0x140cd1040),128))
    if 0x140cd1c40 not in slots:raise ValueError('original static heap allocation vtable changed')
    if 0x140ceb950 not in struct.unpack('<16Q',im.read(0x1419a7460,128)):raise ValueError('original auxiliary allocator vtable changed')
    seen={f.address for f in functions};todo=[ctor,0x140cd1c40,0x140ceb950]
    while todo:
        a=todo.pop()
        if a in seen:continue
        if len(seen)>=128:raise ValueError('static heap closure budget')
        f=Function(im,a,None,max_instructions=512,allow_calls=True,allow_tail=True,allow_indirect_calls=True)
        functions.append(f);seen.add(a);todo.extend(sorted(f.calls|f.tails))
    return roots
prepare_image=vm_prefix.prepare_image

def driver_extra(driver):
    driver=driver.replace('/* EXTRA_INCLUDES */','static const uint64_t vm_windows[]={/* VM_SNAPSHOT_WINDOWS */};\n#include "vm64.h"\nstatic _Thread_local SeVm vm;\nstatic _Thread_local int vm_ready;\n/* EXTRA_INCLUDES */')
    driver=driver.replace('/* EXTRA_INITIALIZE */',f'''if(n>4){{
        if(vm_ready&&se_vm_destroy(NULL,&vm))abort();
        if(se_vm_setup(c,&vm,&heap,{constant(VM)},{constant(VM_SIZE)},UINT64_C(0x10000000)))abort();vm_ready=1;
    }}
    /* EXTRA_INITIALIZE */''')
    driver=driver.replace('/* EXTRA_OUTPUT */',f'''{{uint64_t description[{DESC_WORDS}]={{vm.count,vm.cursor,vm.committed}};
        for(unsigned i=0;i<vm.count;++i){{description[3+i*3]=vm.blocks[i].base;description[4+i*3]=vm.blocks[i].size;description[5+i*3]=vm.blocks[i].committed;}}
        if(fwrite(description,1,sizeof(description),output)!=sizeof(description))return 5;
        for(size_t i=0;i<sizeof(vm_windows)/sizeof(vm_windows[0]);++i){{uint8_t data[{WINDOW}]={{0}};uint64_t address=vm_windows[i];
            for(size_t page=0;page<{WINDOW};page+=4096){{uint64_t current=address+page;
                for(unsigned j=0;j<vm.count;++j){{SeVmReservation*r=&vm.blocks[j];
                    for(unsigned k=0;k<r->span_count;++k){{SeVmSpan span=r->spans[k];uint64_t start=r->base+span.offset;
                        if(current>=start&&current-start<span.size){{uint8_t*p=se_ptr(&c,current,4096,0);if(!p)return 5;memcpy(data+page,p,4096);}}
                    }}
                }}
            }}
            if(fwrite(data,1,sizeof(data),output)!=sizeof(data))return 5;
        }}
        uint64_t spans[{SPAN_WORDS}]={{0}};
        for(unsigned i=0;i<vm.count;++i){{SeVmReservation*r=&vm.blocks[i];size_t k=i*(1+2*SE_VM_SPANS);spans[k]=r->span_count;
            for(unsigned j=0;j<r->span_count;++j){{spans[k+1+2*j]=r->base+r->spans[j].offset;spans[k+2+2*j]=r->base+r->spans[j].offset+r->spans[j].size;}}}}
        if(fwrite(spans,1,sizeof(spans),output)!=sizeof(spans))return 5;
    }}
    /* EXTRA_OUTPUT */''')
    driver=driver.replace('/* EXTRA_FINALIZE */','if(vm_ready&&se_vm_destroy(&c,&vm))abort();vm_ready=0;\n/* EXTRA_FINALIZE */')
    return locks.driver_extra(driver)

def finalize_driver(directory):
    if SNAPSHOT_LAYOUT is None:raise AssertionError('missing original VM access layout')
    (directory/'unlifted-vtable-targets.json').write_text(json.dumps(list(map(hex,sorted(NEEDED_TARGETS))))+'\n')
    if NEEDED_TARGETS:raise AssertionError(f'unlifted original heap vtable targets: {list(map(hex,sorted(NEEDED_TARGETS)))}')
    p=directory/'driver.c';s=p.read_text();s=s.replace('/* VM_SNAPSHOT_WINDOWS */',','.join(constant(a)for a in SNAPSHOT_LAYOUT));p.write_text(s)

class Oracle(locks.Oracle):
    tail_size=locks.Oracle.tail_size+DESC_WORDS*8
    def __init__(self,im,uc,bindings,functions):
        global SNAPSHOT_LAYOUT,NEEDED_TARGETS
        SNAPSHOT_LAYOUT=None;NEEDED_TARGETS=set()
        super().__init__(im,uc,bindings,functions)
        self.extra_globals.update(range(STATIC_HEAP,STATIC_HEAP+STATIC_HEAP_SIZE,8))
        # Six original auxiliary allocator objects (16-byte node/8-byte allocator pairs), initialized
        # indirectly through RCX after the main/static heaps.
        for a,size in ((0x140cd298b,16),(0x140cd29a2,8),(0x140cd29af,16),(0x140cd29c1,8),(0x140cd29ce,16),(0x140cd29e0,8)):
            target=rip_target(im,a);self.extra_globals.update(range(target,target+size,8))
        self.vm_imports={int(b['thunk'],16)for b in bindings if b['name']=='VirtualAlloc'}
        self.vtable_candidates=set()
        for a in (0x140ccfb3c,0x140cd0231,0x140cd1040):self.vtable_candidates.update(struct.unpack('<16Q',im.read(rip_target(im,a),128)))
        self.native_roots={f.address for f in functions}
        self.vm_mappings=[];self.blocks=[];self.vm_spans={};self.touched=set()
        uc.hook_add(unicorn.UC_HOOK_MEM_READ|unicorn.UC_HOOK_MEM_WRITE,self.access)
    def access(self,_uc,_kind,address,size,_value,_data):
        if VM<=address<VM+VM_SIZE:self.check_vm(address,size)
    def check_vm(self,address,size):
        for base,reserved,committed in self.blocks:
            if any(lo<=address and address+size<=hi for lo,hi in self.vm_spans.get(base,[])):
                if size:
                    for start in range(address&~(WINDOW-1),((address+size-1)&~(WINDOW-1))+1,WINDOW):
                        if start not in self.touched:
                            self.touched.add(start);self.additional_memory+=((start,start+WINDOW),)
                return
        raise AssertionError(f'original VM access outside committed storage: {address:#x}+{size:#x}')
    def setup(self):
        super().setup()
        for a,n in self.vm_mappings:self.uc.mem_unmap(a,n)
        self.vm_mappings=[];self.blocks=[];self.vm_spans={};self.cursor=0;self.total_commit=0;self.vm_calls=[];self.touched=set()
        self.additional_memory=locks.Oracle.additional_memory
    def dispatch_lines(self):
        return super().dispatch_lines()+[f'case {constant(a)}:return se_vm_alloc_import(c,&vm);'for a in self.vm_imports]
    def commit_vm(self,address,size):
        first=(address//4096)*4096;last=((address+size+4095)//4096)*4096
        block=next((b for b in self.blocks if b[0]<=first and last<=b[0]+b[1]),None)
        if block is None:raise AssertionError('original commit outside reserved address range')
        old=self.vm_spans[block[0]];missing=[];cursor=first
        for lo,hi in old:
            if hi<=cursor:continue
            if lo>=last:break
            if cursor<lo:missing.append((cursor,min(lo,last)))
            cursor=max(cursor,min(hi,last))
        if cursor<last:missing.append((cursor,last))
        extra=sum(hi-lo for lo,hi in missing)
        if self.total_commit+extra>0x10000000:raise AssertionError('fixture VM commit budget')
        merged=[]
        for lo,hi in sorted(old+[(first,last)]):
            if merged and lo<=merged[-1][1]:merged[-1]=(merged[-1][0],max(merged[-1][1],hi))
            else:merged.append((lo,hi))
        if len(merged)>MAX_SPANS:raise AssertionError('fixture VM sparse span capacity')
        for lo,hi in missing:self.uc.mem_map(lo,hi-lo);self.vm_mappings.append((lo,hi-lo))
        self.vm_spans[block[0]]=merged;block[2]+=extra;self.total_commit+=extra
        return first
    def hook(self,address):
        if address in self.vtable_candidates and address not in self.native_roots:NEEDED_TARGETS.add(address)
        u=self.uc
        if address in self.vm_imports:
            a,n,flags,protect=[u.reg_read(r)for r in (ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)]
            if protect!=4 or not n:raise AssertionError('unexpected original VM protection/size')
            self.vm_calls.append([hex(a),hex(n),hex(flags),hex(protect)])
            if flags==0x2000 and not a:
                if len(self.blocks)==MAX_VM:raise AssertionError('fixture VM capacity')
                base=VM+((self.cursor+65535)//65536)*65536;size=((n+4095)//4096)*4096
                if base+size>VM+VM_SIZE:raise AssertionError('fixture VM space exhausted')
                self.blocks.append([base,size,0]);self.vm_spans[base]=[];self.cursor=base-VM+size
                result=base
            elif flags==0x1000:
                result=self.commit_vm(a,n)
            else:raise AssertionError(f'original VM mode requires implementation: {a:#x}/{n:#x}/{flags:#x}')
            self.service_hits.add('VirtualAlloc');self.ret(result);return True
        name=self.heap_cs_imports.get(address);a=u.reg_read(ux.UC_X86_REG_RCX)
        if name=='InitializeCriticalSection':
            if a in self.heap_cs or len(self.heap_cs)>=127:raise AssertionError(f'original CS initialization/capacity {a:#x}, count={len(self.heap_cs)}, duplicate={a in self.heap_cs}')
            if VM<=a<VM+VM_SIZE:self.check_vm(a,40)
            u.mem_write(a,bytes(40));self.write(a+8,0xffffffff,4);self.heap_cs[a]=0;self.service_hits.add(name);self.ret(0);return True
        if address in self.memset_imports:
            n=u.reg_read(ux.UC_X86_REG_R8)
            if heap.HEAP<=a<heap.HEAP+heap.HEAP_SIZE:
                if not any(base<=a and n<=size and a-base<=size-n for base,size in self.allocations):raise AssertionError('native heap memset bounds')
                value=u.reg_read(ux.UC_X86_REG_RDX)&255;u.mem_write(a,bytes([value])*n);self.service_hits.add('memset');self.ret(a);return True
            if VM<=a<VM+VM_SIZE:
                self.check_vm(a,n);value=u.reg_read(ux.UC_X86_REG_RDX)&255
                u.mem_write(a,bytes([value])*n);self.service_hits.add('memset');self.ret(a);return True
        return super().hook(address)
    def tail(self):
        global SNAPSHOT_LAYOUT
        if SNAPSHOT_LAYOUT is None:SNAPSHOT_LAYOUT=tuple(sorted(self.touched))
        if not self.touched.issubset(SNAPSHOT_LAYOUT):raise AssertionError('new VM footprint outside recorded original snapshot layout')
        self.tail_size=locks.Oracle.tail_size+(DESC_WORDS+SPAN_WORDS)*8+len(SNAPSHOT_LAYOUT)*WINDOW
        values=[len(self.blocks),self.cursor,self.total_commit]+[x for b in self.blocks for x in b]
        values+=[0]*(DESC_WORDS-len(values));memory=[]
        for address in SNAPSHOT_LAYOUT:
            data=bytearray(WINDOW)
            for page in range(0,WINDOW,4096):
                current=address+page
                if any(lo<=current and current+4096<=hi for spans in self.vm_spans.values()for lo,hi in spans):data[page:page+4096]=self.uc.mem_read(current,4096)
            memory.append(data)
        spans=[]
        for i in range(MAX_VM):
            segments=self.vm_spans[self.blocks[i][0]]if i<len(self.blocks)else[]
            spans.extend([len(segments)]+[x for span in segments for x in span]+[0]*(2*(MAX_SPANS-len(segments))))
        return struct.pack('<'+'Q'*len(values),*values)+b''.join(memory)+struct.pack('<'+'Q'*len(spans),*spans)+heap.Oracle.tail(self)


if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=256)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='heap_complete_prefix',entry_only=True)
    else:check(a.directory,a.actual,a.output)
