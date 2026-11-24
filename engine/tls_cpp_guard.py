#!/usr/bin/env python3
"""Original string-pool lazy-init guard runs with mapped static TLS and locks.

The next untranslated target is its actual first array-constructor callback.
No guard success is fabricated and no C++ callback is skipped/completed early.
"""
import argparse,json
from pathlib import Path
from lift import constant
from win_initializers import rip_target
import tls_cpp_prefix as tls

BASE,SIZE=tls.BASE,tls.SIZE
BOUNDARY=0x140cef7e0
STOP_DESCRIPTION='explicit SE_TARGET at first original string-pool lock-array constructor after real TLS-based lazy-init guard'
FRONTIER_DESCRIPTION='fourth C++ active but incomplete; array constructors/allocator, PE TLS callbacks and boot remain open'

def extend(im,functions):
    roots=tls.extend(im,functions)
    if rip_target(im,0x140cefbb0)!=BOUNDARY:raise ValueError('original lock-array constructor changed')
    return roots

prepare_image=tls.prepare_image
driver_extra=tls.driver_extra

class Oracle(tls.Oracle):
    def __init__(self,im,uc,bindings,functions):
        super().__init__(im,uc,bindings,functions)
        self.extra_globals.add(rip_target(im,0x140cefb8f)&~7)
    def dispatch_lines(self):
        # The preceding slice intentionally stopped at this supported import;
        # this slice executes it and retains the actual later callback stop.
        return super().dispatch_lines()+[f'case {constant(tls.BOUNDARY)}:return se_win_import(c,&win,SE_WIN_ENTER_CS);']

if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=2816)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':
        prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='tls_cpp_guard')
        file=a.directory/'oracle.json';d=json.loads(file.read_text());d['static_tls']=tls.DESCRIPTOR;d['static_tls_bytes_compared']=tls.TLS_SIZE
        d['limitations'].append('static TLS copy only, no PE TLS callbacks; fourth C++ initializer remains incomplete')
        file.write_text(json.dumps(d,indent=2)+'\n')
    else:check(a.directory,a.actual,a.output)
