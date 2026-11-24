#!/usr/bin/env python3
"""Read-only PE64 EH census. Output structural counts only, never image bytes.

Import handlers are resolved through their real FF25/IAT stubs. The pinned
static CRT handler identities below are pinned by SHA256 and identified from
original wrapper/common/check-cookie control flow and FH3 magic comparisons.
Every chained .pdata record is counted at its effective handler as well as
separately in direct counts. This is metadata inventory, never execution.
"""
import argparse, collections, hashlib, json, pathlib, struct
STATIC = {
 '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f':
     {0x153cc84:'__GSHandlerCheck',0x153cd00:'__GSHandlerCheck_EH'},
 '1d6f5aa25ac2f1e55d3fd89cd5b33edd4de3709bf0353c75ab8645cebc087fa5':
     {0x22567c:'__CxxFrameHandler3',0x227008:'__GSHandlerCheck'},
 'f8636ccc37bbfc84107992b60e4226eb7237417112267ed64b08f72983ac4314':
     {0x70740:'__GSHandlerCheck'},
}
class PE:
 def __init__(self,path):
  raw=pathlib.Path(path).read_bytes();self.sha=hashlib.sha256(raw).hexdigest()
  p=struct.unpack_from('<I',raw,0x3c)[0];assert raw[p:p+4]==b'PE\0\0'
  machine,nsec=struct.unpack_from('<HH',raw,p+4);assert machine==0x8664
  opt=p+24;assert struct.unpack_from('<H',raw,opt)[0]==0x20b
  self.base=struct.unpack_from('<Q',raw,opt+24)[0]
  self.data=bytearray(struct.unpack_from('<I',raw,opt+56)[0]);assert len(self.data)<0x40000000
  hs=struct.unpack_from('<I',raw,opt+60)[0];self.data[:hs]=raw[:hs]
  s=opt+struct.unpack_from('<H',raw,p+20)[0]
  for k in range(nsec):
   vs,va,sz,off=struct.unpack_from('<IIII',raw,s+40*k+8)
   assert va+sz<=len(self.data) and off+sz<=len(raw)
   self.data[va:va+sz]=raw[off:off+sz]
  self.exc,self.esz=struct.unpack_from('<II',raw,opt+112+24);assert self.esz%12==0
  ir=self.u32(opt+112+8);self.imports={}
  while ir and self.u32(ir+12):
   names=self.u32(ir) or self.u32(ir+16);iat=self.u32(ir+16)
   for j in range(65536):
    v=struct.unpack_from('<Q',self.data,names+8*j)[0]
    if not v:break
    if not v>>63:self.imports[iat+8*j]=self.string(v+2)
   ir+=20
 def u32(self,p):return struct.unpack_from('<I',self.data,p)[0]
 def string(self,p):return bytes(self.data[p:self.data.index(0,p)]).decode('ascii')
 def records(self):
  for k in range(self.esz//12):
   b,e,u=struct.unpack_from('<III',self.data,self.exc+12*k);assert b<e and u
   inherited=False
   for depth in range(33):
    ver,pro,n,fr=self.data[u:u+4];assert ver&7==1
    flags=ver>>3;p=(u+4+2*n+3)&~3
    if flags&4:u=self.u32(p+8);inherited=True;continue
    if flags&3:yield dict(begin=b,end=e,unwind=u,handler=self.u32(p),data=p+4,inherited=inherited,frame=fr)
    break
   else:raise ValueError('unwind chain limit')
 def handler_name(self,r):
  if self.data[r:r+2]==b'\xff\x25':
   rel=struct.unpack_from('<i',self.data,r+2)[0]
   if r+6+rel in self.imports:return self.imports[r+6+rel]
  return STATIC.get(self.sha,{}).get(r,'UNCLASSIFIED')
def census(path):
 pe=PE(path);allc=collections.Counter();direct=collections.Counter();rvas=collections.Counter();gs=collections.Counter()
 for r in pe.records():
  name=pe.handler_name(r['handler']);allc[name]+=1;rvas[(name,r['handler'])]+=1
  if not r['inherited']:direct[name]+=1
  if name in ('__GSHandlerCheck','__GSHandlerCheck_EH'):
   d=r['data']+(4 if name.endswith('_EH') else 0);gs[(name,pe.u32(d)&7)]+=1
 names=('__CxxFrameHandler3','__CxxFrameHandler4','__GSHandlerCheck_EH','__GSHandlerCheck_EH4','__GSHandlerCheck','__C_specific_handler','UNCLASSIFIED')
 return dict(image=pathlib.Path(path).name,sha256=pe.sha,pdata_entries=pe.esz//12,
   effective_handler_counts={n:allc[n] for n in names},direct_handler_counts={n:direct[n] for n in names},
   handlers=[dict(name=n,rva=hex(r),count=c) for (n,r),c in sorted(rvas.items())],
   gs_flags=[dict(name=n,flags=f,count=c) for (n,f),c in sorted(gs.items())])
if __name__=='__main__':
 ap=argparse.ArgumentParser();ap.add_argument('images',nargs='+');ap.add_argument('--output');a=ap.parse_args()
 result=[census(p) for p in a.images];text=json.dumps(result,indent=2)+'\n'
 if a.output:pathlib.Path(a.output).write_text(text)
 print(text,end='')
 if any(r['effective_handler_counts']['UNCLASSIFIED'] for r in result):raise SystemExit(2)
