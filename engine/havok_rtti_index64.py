#!/usr/bin/env python3
"""Validated Havok/Ni class-vtable seeds and bounded direct-call math candidates.
This attributes ancestry through recovered RTTI, not dynamic type or execution.
Metadata only; no original code bytes in JSON. Private PE stays unchanged.
"""
import argparse,bisect,json,re,struct
from collections import Counter,deque
from pathlib import Path
from pe64 import Image
from body_bundle64 import MAIN_SHA
import lift
from capstone.x86_const import X86_OP_IMM


def recover(im):
 sections=[]
 for s in im.pe.sections:
  if not s.Characteristics&0x20000000:
   lo=im.base+s.VirtualAddress;sections.append((lo,im.read(lo,min(s.Misc_VirtualSize,s.SizeOfRawData))))
 types={}
 for lo,data in sections:
  for m in re.finditer(rb'\.\?A[UV](?:hk|bhk|Ni)[A-Za-z0-9_?$@]{1,200}\x00',data):
   types[lo+m.start()-16]=m.group()[:-1].decode('ascii')
 cols={}
 for lo,data in sections:
  for m in re.finditer(b'\x01\x00\x00\x00',data):
   offset=m.start();col=lo+offset
   if col%4 or offset+24>len(data):continue
   h=struct.unpack_from('<6I',data,offset)
   td=im.base+h[3]
   if td in types and im.base+h[5]==col:cols[col]=(td,h[1])
 vtables=[]
 for lo,data in sections:
  for offset in range((-lo)%8,len(data)-7,8):
   col=struct.unpack_from('<Q',data,offset)[0]
   if col not in cols:continue
   td,objoff=cols[col];vt=lo+offset+8;methods=[]
   for j in range(64):
    try:target=struct.unpack('<Q',im.read(vt+8*j,8))[0]
    except (ValueError,struct.error):break
    if not im.executable(target):break
    methods.append(hex(target))
   if methods:vtables.append(dict(name=types[td],type_descriptor=hex(td),COL=hex(col),object_offset=objoff,vtable=hex(vt),methods=methods))
 return vtables


def walk(im,vtables,depth_limit):
 ends={a:b for a,b,_ in im.unwind_ranges()};starts=sorted(ends);owners={};fanin=Counter();rejected=Counter();pending=deque()
 for row in vtables:
  for target in row['methods']:pending.append((int(target,0),0,row['name']))
 processed=set();depths={};functions={};edge_sites=set()
 while pending:
  a,depth,name=pending.popleft();owners.setdefault(a,set()).add(name);depths[a]=min(depths.get(a,depth),depth)
  # Propagate each ancestry independently; bounded names set avoids cycles.
  key=(a,name)
  if key in processed:continue
  processed.add(key)
  if len(processed)>300000:raise ValueError('RTTI closure pair limit')
  k=bisect.bisect_right(starts,a);bound=ends.get(a,starts[k] if k<len(starts) else a+16384)
  if a not in functions:
   try:functions[a]=lift.Function(im,a,bound,max_instructions=2048,max_span=16384,allow_calls=True,allow_indirect_calls=True,allow_tail=True,allow_untranslated=True)
   except Exception as e:rejected[type(e).__name__]+=1;functions[a]=None
  f=functions[a]
  if f is None:continue
  if depth==depth_limit:continue
  for ins in f.instructions.values():
   if ins.mnemonic in ('call','jmp') and ins.operands and ins.operands[0].type==X86_OP_IMM:
    t=ins.operands[0].imm
    if ins.mnemonic=='jmp' and t in f.instructions:continue
    if im.executable(t):
     if (ins.address,t) not in edge_sites:fanin[t]+=1;edge_sites.add((ins.address,t))
     pending.append((t,depth+1,name))
 return {hex(a):d for a,d in sorted(depths.items())},{hex(a):sorted(names) for a,names in sorted(owners.items())},{hex(a):n for a,n in sorted(fanin.items())},dict(rejected)


def main():
 p=argparse.ArgumentParser();p.add_argument('--image',required=True);p.add_argument('--out',required=True);p.add_argument('--depth',type=int,default=2);a=p.parse_args();im=Image(a.image)
 if im.sha256!=MAIN_SHA:raise ValueError('pinned image mismatch')
 out=Path(a.out);out.mkdir(parents=True,exist_ok=True);vt=recover(im);index,ancestry,fanin,rejected=walk(im,vt,a.depth)
 (out/'rtti-index.json').write_text(json.dumps(index,indent=2)+'\n')
 report=dict(schema='se64-rtti-math-candidates-v1',image_sha256=im.sha256,depth=a.depth,static_only=True,vtables=vt,ancestry=ancestry,static_incoming_reference_count=fanin,rejected=rejected)
 (out/'rtti-ancestry.json').write_text(json.dumps(report,indent=2)+'\n')
 print(json.dumps(dict(validated_vtables=len(vt),validated_classes=len({r['name'] for r in vt}),candidate_entries=len(index),depth=a.depth)),flush=True)
if __name__=='__main__':main()
