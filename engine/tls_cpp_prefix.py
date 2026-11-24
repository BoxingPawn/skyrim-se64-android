#!/usr/bin/env python3
"""Actual static TLS template lets entry reach the original string-pool guard.

Stops explicitly before the first EnterCriticalSection in that guard. No TLS
callbacks, completed fourth C++ initializer, general TLS lifecycle or boot.
"""
import argparse,json
from pathlib import Path
from lift import Function,constant
import static_cpp_initializers as previous
from win_initializers import rip_target

BASE,SIZE=previous.BASE,previous.SIZE
TLS=0x600000000
TLS_SIZE=16384
BOUNDARY=None # assigned from the actual EnterCriticalSection import ordering
STOP_DESCRIPTION='explicit SE_TARGET at original string-pool guard EnterCriticalSection after four C and first three C++ callbacks'
FRONTIER_DESCRIPTION='static TLS copied and fourth C++ entered, not completed; pool guard/allocator and PE TLS callbacks remain open'
DESCRIPTOR=None

def extend(im,functions):
    global BOUNDARY,DESCRIPTOR
    roots=previous.extend(im,functions)
    imports=[entry for dll in im.pe.DIRECTORY_ENTRY_IMPORT for entry in dll.imports]
    indices=[i for i,e in enumerate(imports)if e.name==b'EnterCriticalSection']
    if len(indices)!=1:raise ValueError('unexpected EnterCriticalSection imports')
    BOUNDARY=0x7001000000+16*indices[0]
    t=im.pe.DIRECTORY_ENTRY_TLS.struct
    DESCRIPTOR={'raw_address':t.StartAddressOfRawData,'raw_size':t.EndAddressOfRawData-t.StartAddressOfRawData,
                'zero_fill':t.SizeOfZeroFill,'index_slot':t.AddressOfIndex,'index':0}
    if DESCRIPTOR['raw_size']+DESCRIPTOR['zero_fill']>TLS_SIZE:raise ValueError('bounded TLS storage too small')
    seen={f.address for f in functions};todo=[0x140007bd0];bounds={a:b for a,b,_ in im.unwind_ranges()}
    fragments=(0x140cedff0,0x140cc5b80,0x1401947e0,0x14062ac10)
    while todo:
        a=todo.pop()
        if a in seen:continue
        if len(seen)>=128:raise ValueError('string-pool closure budget')
        f=Function(im,a,None if a in fragments else bounds.get(a),max_instructions=512,
                   allow_calls=True,allow_tail=True,allow_indirect_calls=True)
        functions.append(f);seen.add(a);todo.extend(sorted(f.calls|f.tails))
    return roots

def prepare_image(loaded):
    descriptor=loaded.prepare_tls(0)
    if descriptor['raw_size']!=DESCRIPTOR['raw_size']:raise ValueError('TLS image preparation mismatch')

def driver_extra(driver):
    driver=driver.replace('/* EXTRA_BUFFERS */',',tls_memory[16384] /* EXTRA_BUFFERS */')
    driver=driver.replace('/* EXTRA_REGIONS */','/* EXTRA_REGIONS */,'+
                          '{UINT64_C(0x600000000),sizeof(tls_memory),tls_memory,1}')
    setup=f'''if(n>4){{
        memset(r[4].data,0,r[4].size);
        if(se_tls_attach(c,0,UINT64_C(0x400000100),64,r[4].base,
            {constant(DESCRIPTOR['raw_address'])},{DESCRIPTOR['raw_size']},{DESCRIPTOR['zero_fill']}))abort();
    }}'''
    driver=driver.replace('/* EXTRA_INITIALIZE */',setup+'\n/* EXTRA_INITIALIZE */')
    driver=driver.replace('/* EXTRA_OUTPUT */','if(fwrite(tls_memory,1,sizeof(tls_memory),output)!=sizeof(tls_memory))return 5;\n/* EXTRA_OUTPUT */')
    return previous.driver_extra(driver)

class Oracle(previous.Oracle):
    tail_size=previous.Oracle.tail_size+TLS_SIZE
    additional_memory=((TLS,TLS+TLS_SIZE),)
    def __init__(self,im,uc,bindings,functions):
        super().__init__(im,uc,bindings,functions)
        self.template=im.read(DESCRIPTOR['raw_address'],DESCRIPTOR['raw_size'])+bytes(DESCRIPTOR['zero_fill'])
        self.extra_globals.add(DESCRIPTOR['index_slot']&~7)
        self.extra_globals.add(rip_target(im,0x140007bdb)&~7)
        uc.mem_map(TLS,TLS_SIZE)
    def setup(self):
        super().setup();self.uc.mem_write(TLS,self.template+bytes(TLS_SIZE-len(self.template)))
        self.write(0x400000100,TLS)
    def dispatch_lines(self):
        prefix=f'case {constant(BOUNDARY)}:'
        return [line for line in super().dispatch_lines()if not line.startswith(prefix)]
    def tail(self):return bytes(self.uc.mem_read(TLS,TLS_SIZE))+super().tail()

if __name__=='__main__':
    from crt_prefix import prepare,check
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='mode',required=True)
    a=s.add_parser('prepare');a.add_argument('exe',type=Path);a.add_argument('directory',type=Path);a.add_argument('--cases',type=int,default=2816)
    a=s.add_parser('check');a.add_argument('directory',type=Path);a.add_argument('actual',type=Path);a.add_argument('--output',type=Path,required=True)
    a=p.parse_args()
    if a.mode=='prepare':
        prepare(a.exe,a.directory,a.cases,initializers=True,synchronization=True,initializer_stage='tls_cpp_prefix')
        from importlib import import_module
        # prepare imports the stage by name; when this file is __main__, its
        # active stage globals live in that imported module, not __main__.
        active=import_module('tls_cpp_prefix')
        file=a.directory/'oracle.json';d=json.loads(file.read_text());d['static_tls']=active.DESCRIPTOR;d['static_tls_bytes_compared']=TLS_SIZE
        d['limitations'].append('PE module TLS index assigned once; per-thread template copy only, no callbacks or complete TLS lifecycle')
        file.write_text(json.dumps(d,indent=2)+'\n')
    else:check(a.directory,a.actual,a.output)
