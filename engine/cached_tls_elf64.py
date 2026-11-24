"""Fail closed if an emitted ARM64 cached-TLS helper reads TPIDR_EL0.

Entry functions deliberately retain dynamic TLS descriptors, safe after dlopen
and for existing/new pthreads. The explicit-context helpers must not resolve
their own TLS addresses again. This is a static native-code audit, not device
execution or a claim about arbitrary callback/native-provider internals.
"""
import argparse
import json
import struct
from pathlib import Path
from tls_dlopen64 import require_dynamic_tls


def audit_cached_helpers64(path):
    path=Path(path);tls=require_dynamic_tls(path);data=path.read_bytes()
    header=struct.unpack_from('<16sHHIQQQIHHHHHH',data)
    if header[2]!=183:raise ValueError('cached-helper audit requires ARM64 ELF')
    sections=[struct.unpack_from('<IIQQQQIIQQ',data,header[6]+i*header[11]) for i in range(header[12])]
    rows=[]
    for section in sections:
        if section[1]!=2:continue # complete, unstripped static symbol table
        if section[9]!=24 or section[5]%24:raise ValueError('bad ELF symtab')
        strings=sections[section[6]];names=data[strings[4]:strings[4]+strings[5]]
        for at in range(section[4],section[4]+section[5],24):
            name,info,other,which,address,size=struct.unpack_from('<IBBHQQ',data,at)
            if not size or info&15!=2 or which>=len(sections):continue
            end=names.find(b'\0',name)
            if end<0:raise ValueError('bad symbol name')
            symbol=names[name:end].decode()
            if not symbol.startswith('se_cached_tls_'):continue
            text=sections[which];offset=text[4]+address-text[3]
            if size%4 or offset<text[4] or offset+size>text[4]+text[5]:raise ValueError('bad ARM helper range')
            words=struct.unpack_from('<'+'I'*(size//4),data,offset)
            reads=[hex(address+4*i) for i,word in enumerate(words) if word&0xffffffe0==0xd53bd040]
            rows.append({'symbol':symbol,'address':hex(address),'bytes':size,'thread_pointer_reads':reads})
    if not rows:raise ValueError('no emitted cached TLS helpers; cannot audit vacuously')
    report={'path':str(path),'tls':tls,'cached_helpers':rows,'pass':not any(row['thread_pointer_reads'] for row in rows),
            'scope':'direct cached-helper code only; entry/callback TLS retained; no execution'}
    if not report['pass']:raise ValueError('cached TLS helper still resolves thread storage: '+json.dumps(report))
    return report


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('elf',nargs='+');args=p.parse_args()
    for name in args.elf:print(json.dumps(audit_cached_helpers64(name)))
