#!/usr/bin/env python3
"""Fresh metadata-only PE import census; use the actual dispatcher and exports.

CLI is compatible with the former three positional/options interface. Output
schema 2 distinguishes data, explicit stops and verified contracts. The former
blanket MSVCP range shortcut overcounted unsupported exports.
"""
import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path
import pefile
from port.import_inventory64 import inventory


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('exe',type=Path);p.add_argument('driver',type=Path)
    p.add_argument('--out',required=True,type=Path)
    p.add_argument('--source',type=Path,default=Path(__file__).resolve().parent)
    p.add_argument('--evidence',type=Path)
    a=p.parse_args()
    pe=pefile.PE(str(a.exe),fast_load=True)
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_IMPORT']])
    manifest=[];index=0
    for dll in pe.DIRECTORY_ENTRY_IMPORT:
        for imp in dll.imports:
            name=imp.name.decode() if imp.name else f'#{imp.ordinal}'
            manifest.append(f'{0x7001000000+16*index:x} {dll.dll.decode()} {name} {imp.address:x}')
            index+=1
    result=inventory(a.driver.read_text(), '\n'.join(manifest), a.source,
                     evidence=json.loads(a.evidence.read_text()) if a.evidence else None)
    result['image_sha256']=hashlib.sha256(a.exe.read_bytes()).hexdigest()
    by=defaultdict(lambda:[0,0])
    for row in result['rows']:
        by[row['dll']][0]+=1;by[row['dll']][1]+=row['routed']
    result['by_dll']=dict(by)
    a.out.write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({k:result[k] for k in ('imports','routed','callable_routed','imported_data','statuses')}))


if __name__=='__main__':main()
