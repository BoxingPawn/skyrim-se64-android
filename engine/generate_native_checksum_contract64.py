#!/usr/bin/env python3
"""Lift two pinned checksum leaves for a private, isolated differential test.

Writes original generated code only to a fresh directory outside this checkout.
This never starts a game, modifies an input executable, or rewrites a cache.
"""
import argparse,hashlib,json,re
from pathlib import Path
from native_checksum64 import ROOTS,authenticate,derive


def generate(image,output):
    from lift import Function
    output=Path(output)
    if output.resolve().is_relative_to(Path(__file__).resolve().parent):
        raise ValueError('private generated output must stay outside source checkout')
    if output.exists()and any(output.iterdir()):raise ValueError('fresh private output required')
    authenticate(image);output.mkdir(parents=True,exist_ok=True);rows=[]
    for root in ROOTS:
        fn=Function(image,root,max_instructions=1024,max_span=8192)
        if fn.untranslated:raise ValueError('untranslated checksum instructions')
        canonical='#include "body_abi64.h"\n'+fn.emit(multi_entry=True)
        for name,body in [('original',canonical),('candidate',derive(canonical,root))]:
            body=re.sub(r'\bse_f_([0-9a-f]+)\b',rf'checksum_{name}_\1',body)
            (output/f'{name}-{root:x}.c').write_text(body)
        rows.append(dict(root=hex(root),canonical_sha256=hashlib.sha256(canonical.encode()).hexdigest()))
    metadata=dict(image_sha256=image.sha256,entries=rows,runtime_sha256=hashlib.sha256(Path(__file__).with_name('runtime.h').read_bytes()).hexdigest(),original_game_executed=False)
    (output/'manifest.json').write_text(json.dumps(metadata,indent=2)+'\n');return metadata


def main():
    from pe64 import Image
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--image',type=Path,required=True);p.add_argument('--output',type=Path,required=True);a=p.parse_args()
    m=generate(Image(a.image),a.output);print(json.dumps(dict(roots=len(m['entries']),original_game_executed=False)))

if __name__=='__main__':main()
