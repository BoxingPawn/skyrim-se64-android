import argparse,re,json,bisect
from pathlib import Path
from pe64 import Image
p=argparse.ArgumentParser();p.add_argument('exe');p.add_argument('output');args=p.parse_args()
im=Image(args.exe);ranges=im.unwind_ranges();starts=[r[0] for r in ranges]
def owner(pc):
 j=bisect.bisect_right(starts,pc)-1
 return hex(ranges[j][0]) if j>=0 and pc<ranges[j][1] else None
helpers={0x140cbef60,0x140cbef70,0x140cbf3a0,0x140cbf410,0x140cc0200}
vtables={0x1419a29e0,0x1419a2e50,0x1419a2f20,0x1419a33f0}
refs=[];calls=[];vrefs=[];decoder=im.decoder;decoder.detail=False;decoder.skipdata=True;instructions=0
pat=re.compile(r'\[rip ([+-]) (0x[0-9a-f]+)\]')
for lo,hi in im.code:
 for pc,size,mn,op in decoder.disasm_lite(im.read(lo,hi-lo),lo):
  instructions+=1
  if 'rip ' in op:
   m=pat.search(op)
   if m:
    target=pc+size+int(m[2],16)*(1 if m[1]=='+' else -1)
    row=dict(address=hex(pc),function=owner(pc),target=hex(target),operation=mn)
    if 0x1431cbb60<=target<=0x1431cbbc8:refs.append(row)
    if target in vtables:vrefs.append(row)
  if mn in ('call','jmp') and op.startswith('0x'):
   if int(op,16) in helpers:calls.append(dict(address=hex(pc),function=owner(pc),target=op,operation=mn))
r=dict(image_sha256=im.sha256,decoded_instructions=instructions,raw_code_scan_includes_data_candidates=True,global_refs=refs,helper_calls=calls,vtable_refs=vrefs,limitations=['Linear executable-section decode includes data candidates and skips invalid bytes; not execution coverage.','Tracks known native-audio pointer storage/getter boundaries; arbitrary indirect aliasing remains unproven.'])
out=Path(args.output);out.write_text(json.dumps(r,indent=2)+'\n')
print(json.dumps(dict(global_refs=len(refs),helper_calls=len(calls),vtable_refs=len(vrefs),outside_audio=[x for x in refs+calls+vrefs if not 0x140cbe000<=int(x['address'],16)<0x140cc6000])))
