#!/usr/bin/env python3
"""Original virtual-heap object construction, through native CS initialization.

Explicit stop at the original VirtualAlloc import before reservation.
"""
import argparse,json,struct
from pathlib import Path
from lift import constant,Function
from win_initializers import rip_target
import heap_objects_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
support_files=previous.support_files
STOP_DESCRIPTION='explicit SE_TARGET at original VirtualAlloc, after original virtual-heap object and native critical-section initialization'
FRONTIER_DESCRIPTION='fourth C++ incomplete; actual VirtualAlloc reserve/commit and string intern still open'

def extend(im,functions):
    global BOUNDARY
    roots=previous.extend(im,functions)
    # This is the actual indirect vtable target reached by cd3824. Static
    # direct-call closure alone does not discover it; verify the original slot.
    table=rip_target(im,0x140ccfb3c)
    target=struct.unpack('<Q',im.read(table+0x78,8))[0]
    if target!=0x140ccfc60:raise ValueError('original heap reserve vtable changed')
    seen={f.address for f in functions};todo=[target];bounds={a:b for a,b,_ in im.unwind_ranges()}
    while todo:
        a=todo.pop()
        if a in seen:continue
        if len(seen)>=128:raise ValueError('heap reserve closure budget')
        f=Function(im,a,bounds.get(a),max_instructions=512,allow_calls=True,allow_tail=True,allow_indirect_calls=True)
        functions.append(f);seen.add(a);todo.extend(sorted(f.calls|f.tails))
    symbols=[e for dll in im.pe.DIRECTORY_ENTRY_IMPORT for e in dll.imports]
    BOUNDARY=0x7001000000+16*next(i for i,e in enumerate(symbols)if e.name==b'VirtualAlloc')
    return roots
prepare_image=previous.prepare_image
driver_extra=previous.driver_extra
class Oracle(previous.Oracle):
    def __init__(self,im,uc,bindings,functions):
        super().__init__(im,uc,bindings,functions)
        self.heap_cs_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in ('InitializeCriticalSection','EnterCriticalSection','LeaveCriticalSection')}
    def setup(self):
        super().setup();self.heap_cs={}
    def dispatch_lines(self):
        return super().dispatch_lines()+[f'case {constant(a)}:return se_win_import(c,&win,SE_WIN_INIT_CS_VOID);'for a,name in self.heap_cs_imports.items()if name=='InitializeCriticalSection']
    def hook(self,address):
        from unicorn import x86_const as ux
        name=self.heap_cs_imports.get(address);a=self.uc.reg_read(ux.UC_X86_REG_RCX)
        if name=='InitializeCriticalSection':
            if a!=previous.HEAP+40 or a in self.heap_cs:raise AssertionError('unexpected original heap CS')
            self.uc.mem_write(a,bytes(40));self.write(a+8,0xffffffff,4);self.heap_cs[a]=0
        elif name in ('EnterCriticalSection','LeaveCriticalSection')and a in self.heap_cs:
            depth=self.heap_cs[a]+(1 if name=='EnterCriticalSection'else -1)
            if depth<0:raise AssertionError('invalid heap lock release')
            self.heap_cs[a]=depth;self.write(a+8,depth-1 if depth else 0xffffffff,4);self.write(a+12,depth,4);self.write(a+16,self.fixture_thread_id if depth else 0)
        else:return super().hook(address)
        self.service_hits.add(name);self.ret(0);return True
    def tail(self):
        if len(self.heap_cs)!=1:raise AssertionError('original heap CS initialization not reached')
        return super().tail()

if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=256)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':
        prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='heap_reserve_prefix',entry_only=True)
        file=a.directory/'oracle.json';d=json.loads(file.read_text());d.update(native_allocations_per_entry=[24,688],guest_heap_snapshot_bytes=previous.HEAP_SIZE,heap_native_critical_sections=1,static_tls=previous.tls.DESCRIPTOR,static_tls_bytes_compared=previous.tls.TLS_SIZE,pool_bytes_compared=previous.pool.POOL_SIZE,lock_bytes_compared=previous.pool.LOCK_SIZE,heap_context_bytes_compared=0x480,memory_status_profiles=8)
        file.write_text(json.dumps(d,indent=2)+'\n')
    else:check(a.directory,a.actual,a.output)
