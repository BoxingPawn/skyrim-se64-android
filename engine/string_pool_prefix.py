#!/usr/bin/env python3
"""Execute original TLS lazy guard and all 32 original pool-lock constructors.

Compare the complete 512-KiB pool and lock storage, stopping before original
string-entry creation. Constructor callbacks and guard/epoch transitions are
actual SE instructions; native services are independent contracts.
"""
import argparse,json
from pathlib import Path
from lift import Function
from win_initializers import rip_target
import tls_cpp_guard as guard
import tls_cpp_prefix as tls

BASE,SIZE=guard.BASE,guard.SIZE
BOUNDARY=0x140cef830
STOP_DESCRIPTION='explicit SE_TARGET before original string-entry creation, after pool lock-array construction and TLS guard completion'
FRONTIER_DESCRIPTION='fourth C++ still active; original string-entry allocation and remaining callbacks/WinMain open'
POOL=None
LOCKS=None
CTOR=0x140cef7e0
DTOR=0x140cef7f0
POOL_SIZE=0x80000
LOCK_SIZE=0x100

def extend(im,functions):
    global POOL,LOCKS
    roots=guard.extend(im,functions);seen={f.address for f in functions}
    for a in (CTOR,DTOR):
        if a not in seen:functions.append(Function(im,a,allow_calls=True,allow_tail=True,allow_indirect_calls=True))
    POOL=rip_target(im,0x140cefbdb);LOCKS=rip_target(im,0x140cefbc0)
    return roots

prepare_image=guard.prepare_image
driver_extra=guard.driver_extra

class Oracle(guard.Oracle):
    def __init__(self,im,uc,bindings,functions):
        super().__init__(im,uc,bindings,functions)
        self.extra_globals.update(range(POOL,POOL+POOL_SIZE,8))
        self.extra_globals.update(range(LOCKS,LOCKS+LOCK_SIZE,8))
        self.ctor_entries=0
    def setup(self):
        super().setup();self.ctor_entries=0
    def hook(self,address):
        from unicorn import x86_const as ux
        if address==CTOR:
            if self.uc.reg_read(ux.UC_X86_REG_RCX)!=LOCKS+self.ctor_entries*8:
                raise AssertionError('unexpected original lock constructor order')
            self.ctor_entries+=1
        if address in self.memset_imports:
            u=self.uc;dest=u.reg_read(ux.UC_X86_REG_RCX);n=u.reg_read(ux.UC_X86_REG_R8)
            if dest==POOL:
                value=u.reg_read(ux.UC_X86_REG_RDX)&255
                if n!=POOL_SIZE or value:raise AssertionError('unexpected original pool zeroing')
                self.service_hits.add('memset');u.mem_write(dest,bytes(n));self.ret(dest);return True
        return super().hook(address)
    def tail(self):
        if self.ctor_entries!=32:raise AssertionError('all original lock constructors must execute')
        return super().tail()

if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=256)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':
        prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='string_pool_prefix',entry_only=True)
        from importlib import import_module
        active=import_module('string_pool_prefix')
        file=a.directory/'oracle.json';d=json.loads(file.read_text())
        d.update(static_tls=tls.DESCRIPTOR,static_tls_bytes_compared=tls.TLS_SIZE,
                 pool_bytes_compared=POOL_SIZE,lock_bytes_compared=LOCK_SIZE,
                 original_lock_constructor_calls_per_entry=32,pool_address=hex(active.POOL),locks_address=hex(active.LOCKS))
        file.write_text(json.dumps(d,indent=2)+'\n')
    else:check(a.directory,a.actual,a.output)
