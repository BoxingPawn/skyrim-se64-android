#!/usr/bin/env python3
"""Local SE64 inventory and selective static translation CLI."""
import argparse
import json
from pathlib import Path
from pe64 import Image
from lift import Function, select, EXTENSION_HEADERS


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mode',choices=('inventory','discover','lift'))
    parser.add_argument('exe',type=Path)
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--seeds',type=Path)
    parser.add_argument('--address',type=lambda x:int(x,0),action='append')
    parser.add_argument('--limit',type=int,default=32)
    parser.add_argument('--calls',action='store_true',help='include bounded, completely supported direct-call closures')
    args=parser.parse_args()
    image=Image(args.exe)
    args.output.parent.mkdir(parents=True,exist_ok=True)
    if args.mode=='inventory':
        result=image.inventory()
    elif args.mode=='discover':
        direct=image.direct_call_seeds()
        result={'input_sha256':image.sha256,'image_base':hex(image.base),
                'direct_call_seed_count':len(direct),
                'direct_call_seeds':[hex(a)for a in sorted(direct)],
                'seeds':[hex(a)for a in sorted(direct|{lo for lo,_,_ in image.unwind_ranges()})],
                'limitations':['candidate roots only; not complete function recovery',
                               'no jump tables, vtables or exception-handler discovery yet']}
    else:
        if args.address:
            if args.calls:
                functions,rejected,translated=select(image,args.address,len(args.address),allow_calls=True)
                if len(functions)!=len(set(args.address)):
                    parser.error('at least one requested call closure is unsupported')
            else:
                functions=[Function(image,a) for a in args.address];rejected={};translated=functions
        else:
            if not args.seeds:
                parser.error('lift requires --address or --seeds')
            data=json.loads(args.seeds.read_text())
            if data['input_sha256']!=image.sha256:
                parser.error('seed file belongs to another executable')
            roots=data.get('direct_call_seeds',data['seeds'])
            functions,rejected,translated=select(image,[int(a,16)for a in roots],args.limit,allow_calls=args.calls)
        bodies='\n\n'.join(f.emit() for f in translated)+'\n'
        headers=sorted(header for header,markers in EXTENSION_HEADERS.items()
                       if any(marker in bodies for marker in markers))
        generated='#include "runtime.h"\n'+''.join(f'#include "{header}"\n' for header in headers)+'\n'+bodies
        generated+='\nstatic int se_dispatch(SeCpu *c,uint64_t target){switch(target){\n'
        generated+='\n'.join(f'case UINT64_C({f.address}):return {f.name}(c);'for f in translated)
        generated+='\ndefault:c->rip=target;c->error=SE_TARGET;return c->error;}}\n'
        args.output.with_suffix('.c').write_text(generated)
        result={'input_sha256':image.sha256,
                'generated':args.output.with_suffix('.c').name,
                'functions':[{'address':hex(f.address),'symbol':f.name,'instructions':len(f.instructions)}for f in functions],
                'translated_addresses':[hex(f.address)for f in translated],
                'direct_call_closures':args.calls,
                'rejections_before_limit':rejected,
                'execution_verified':False,'android_verified':False}
    args.output.write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({k:v for k,v in result.items()if k not in ('seeds','direct_call_seeds','imports','functions')},indent=2))


if __name__=='__main__':
    main()
