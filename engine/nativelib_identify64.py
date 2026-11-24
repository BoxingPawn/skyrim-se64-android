#!/usr/bin/env python3
"""Identify a class-proven LZ4 root and bounded static zlib candidates.

Error-string references and unwind ownership are candidate evidence only;
none establishes a complete z_stream ABI or observes a runtime invocation.
"""
import argparse,json,hashlib
from pathlib import Path
from pe64 import Image
from newgame_closure64 import MAIN_SHA
from capstone import x86
from body_bundle64 import chain_limit_for,lift_target
from savepath_original64 import named_vtable
parser=argparse.ArgumentParser(description='Bounded pinned-library identity evidence, no original bytes emitted')
parser.add_argument('--image',type=Path,required=True)
parser.add_argument('--output',type=Path,required=True)
args=parser.parse_args()
x=Image(args.image)
if x.sha256 != MAIN_SHA:raise ValueError('pinned original GOG image required')
ends={lo:hi for lo,hi,_ in x.unwind_ranges()};starts=sorted(ends);chain=chain_limit_for(x,(ends,starts))
wrapper=lift_target(x,0x1415301b0,None,(ends,starts),chain)
assert 0x1415483e0 in wrapper.calls
strings={};references=[]
for name,q in [('inflate_version',b'inflate 1.'),('deflate_version',b'deflate 1.'),('header_error',b'incorrect header check'),('distance_error',b'invalid distance too far back')]:
 p=x.data.find(q);assert p>=0;strings[name]=x.base+p
# A bounded, byte-form candidate search followed by real decoder validation.
# Only RIP-relative LEA encodings with ModRM mod=00 rm=101 are considered.
for section in x.pe.sections:
 if not section.Characteristics&0x20000000:continue
 start=section.VirtualAddress;data=x.data[start:start+max(section.Misc_VirtualSize,section.SizeOfRawData)]
 for i,b in enumerate(data[:-7]):
  if b not in (0x48,0x4c)or data[i+1]!=0x8d or data[i+2]&0xc7!=5:continue
  pc=x.base+start+i;target=pc+7+int.from_bytes(data[i+3:i+7],'little',signed=True)
  if target not in strings.values():continue
  d=x.decode(pc)
  if d.mnemonic!='lea' or len(d.operands)!=2 or d.operands[1].type!=x86.X86_OP_MEM or d.operands[1].mem.base!=x86.X86_REG_RIP:continue
  owners=[(lo,hi)for lo,hi in ends.items()if lo<=pc<hi]
  references.append(dict(site=hex(pc),string=next(k for k,v in strings.items()if v==target),unwind_owners=[[hex(a),hex(b)]for a,b in owners],status='static candidate only; not execution or ABI identity'))
result=dict(image_sha256=x.sha256,lz4_vtable=named_vtable(x,0x141ac9ed0,'.?AVLZ4Compression@?A0xa1d9a395@@',{3:0x1415301b0}),lz4_wrapper_calls=[hex(t)for t in sorted(wrapper.calls)],lz4_secondary='0x141549620 is a structurally similar independently cross-tested decoder; no class-wrapper provenance claimed',zlib_string_addresses={k:hex(v)for k,v in strings.items()},bounded_zlib_references=references,limitations=['RIP LEA candidates only; absence is not absence of references','No native zlib replacement: no complete z_stream/window/allocation-callback capture','CRC32/static CRT/string hashing not assigned native identities or accelerated'])
args.output.write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(dict(lz4_wrapper_proven=True,zlib_static_reference_candidates=len(references),native_zlib_replacement=False)))
