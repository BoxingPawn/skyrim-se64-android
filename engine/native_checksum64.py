"""Opt-in, hash-authenticated exact-state CRC/Adler loop derivation.

The private canonical translation remains authoritative. This module inserts a
conditional fast loop at three authenticated labels and retains every original
instruction and interior entry as a fallback. No original bytes are stored here.
"""
from __future__ import annotations
import hashlib
from pathlib import Path

MAIN_SHA = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
LOOPS = (
    dict(root=0x140a99d10, head=0x140a99d30, branch=0x140a99dc0, end=0x140a99dc6,
         sha256='4282e666730ae3151c76dc405e8b0b1e865bb2c67e84ae813939340dc75b4c01', kind='crc'),
    dict(root=0x140a81fb0, head=0x140a82080, branch=0x140a82126, end=0x140a8212c,
         sha256='3ef482e798aa7e7f6ae9a96650226bbc06ea4b291d7003547418914d44f0a208', kind='adler_large'),
    dict(root=0x140a81fb0, head=0x140a82180, branch=0x140a8222b, end=0x140a82231,
         sha256='3610aa0bf1fc26d1c5dbdafdaf8495a66d5513499c62f3ea72ffa7bd60d55e03', kind='adler_tail'),
)
ROOTS = tuple(sorted({r['root'] for r in LOOPS}))

# Input60 adds only the independently checked ABI runtime literal c121 -> 634;
# canonical guest instructions and native loop entry admission remain unchanged.
PINNED_SOURCE_SHA256 = {
    0x140a81fb0: frozenset(('956606e9b7109f8fb47e2db26d4a712516c736683ab174f9a03515e97b175616', 'f055e64348d475d20f1a7a8c1db853be9a68fa0cb363bce360f3950a7dbe7224', '26c674530b961a5af0188522d494abc58e529e2339c94f7b8c4fbc4ecfe3d4c2')),
    0x140a99d10: frozenset(('f50364be93eb528544d31ca367c68a13975df79b8420fdc9c65eb561ee92f743', '02d9fa5e1599b27c9e524bb2ed85e062da23f6fefc6ef28aa7bd076723faab95', '6b934cdf10cca8b134915f4c613e5b63ec62906f73c1c4935a5bbe01809687ac')),
}


def authenticate(image):
    if image.sha256 != MAIN_SHA:
        raise ValueError('pinned original image required')
    for row in LOOPS:
        data=image.data[row['head']-image.base:row['end']-image.base]
        if hashlib.sha256(data).hexdigest()!=row['sha256']:
            raise ValueError('checksum loop code identity changed')


def derive(source, root):
    """Use only after canonical source/image digest admission.

    Unknown derived register-span profiles are deliberately rejected: their
    native locals could be live across the inserted native branch.
    """
    if root not in ROOTS:
        raise ValueError('unsupported checksum root')
    if hashlib.sha256(source.encode()).hexdigest() not in PINNED_SOURCE_SHA256[root]:
        raise ValueError('checksum translation source identity is not authenticated')
    if any(marker in source for marker in ('SeRegisterSpan64', 'se_span_', 'se_register_span', 'se_checksum_')):
        raise ValueError('unsupported or previously derived checksum source')
    result=source
    for row in LOOPS:
        if row['root']!=root:
            continue
        head,end=row['head'],row['end']
        if result.count(f'L_{head:x}:\n')!=1 or result.count(f'L_{end:x}:\n')!=1:
            raise ValueError('unique canonical checksum labels required')
        helper=('se_checksum_crc_loop64(c,' if row['kind']=='crc' else 'se_checksum_adler_loop64(c,')
        helper+=f'UINT64_C({row["branch"]:#x})'
        if row['kind']!='crc':helper+=','+str(int(row['kind']=='adler_tail'))
        helper+=')'
        label=f'L_{head:x}:\n'
        hook=label+f'if(se_checksum_enabled64()&&{helper}){{'
        if row['kind']=='crc':hook+=f'if(c->r[10]<c->r[11])goto L_{head:x};'
        hook+=f'goto L_{end:x};}}\n'
        result=result.replace(label,hook,1)
    # This include is intentionally after cached-TLS source setup, if present.
    # The helper reads live runtime policy; it never captures a TLS cell address.
    anchor='#include "body_abi64.h"\n'
    if result.count(anchor)!=1:
        raise ValueError('unique body ABI include required')
    result=result.replace(anchor,anchor+'#include "native_checksum64.h"\n',1)
    return result


def main():
    import argparse,json
    from pe64 import Image
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--image',type=Path,required=True)
    p.add_argument('--source',type=Path,required=True)
    p.add_argument('--output',type=Path,required=True)
    p.add_argument('--root',type=lambda s:int(s,0),required=True)
    p.add_argument('--source-sha256',required=True)
    a=p.parse_args()
    if a.output.resolve().is_relative_to(Path(__file__).resolve().parent):
        raise ValueError('original material must remain outside source checkout')
    authenticate(Image(a.image));data=a.source.read_bytes()
    if hashlib.sha256(data).hexdigest()!=a.source_sha256:
        raise ValueError('canonical source SHA mismatch')
    result=derive(data.decode(),a.root);a.output.parent.mkdir(parents=True,exist_ok=True);a.output.write_text(result)
    print(json.dumps(dict(root=hex(a.root),source_sha256=a.source_sha256,derived_sha256=hashlib.sha256(result.encode()).hexdigest(),default_enabled=False)))


if __name__=='__main__':
    main()
