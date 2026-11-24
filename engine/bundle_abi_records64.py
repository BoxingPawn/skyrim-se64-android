"""Read every retained ARM ELF ABI record; no game or ARM execution."""
from pathlib import Path
import argparse,json,mmap,re,struct
parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--elf',type=Path,required=True);parser.add_argument('--manifest',type=Path,required=True);parser.add_argument('--report',type=Path,required=True);parser.add_argument('--layout-header',type=Path,default=Path(__file__).with_name('body_abi64.h'));args=parser.parse_args()
meta=json.loads(args.manifest.read_text())
expected={int(e['target'],16):e for e in meta['entries']}
header=args.layout_header.read_text();fields=len(re.findall(r'X\(\w+\)',header.split('#define SE_BODY_COUNT64')[0]))
seen=set();layout=None
with args.elf.open('rb') as f,mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as data:
 assert data[:6]==b'\x7fELF\x02\x01' and struct.unpack_from('<H',data,18)[0]==183
 shoff=struct.unpack_from('<Q',data,40)[0];shsize,shnum=struct.unpack_from('<HH',data,58)
 sections=[struct.unpack_from('<IIQQQQIIQQ',data,shoff+i*shsize) for i in range(shnum)]
 for sec in sections:
  if sec[1]!=2:continue
  names=sections[sec[6]]
  for off in range(sec[4],sec[4]+sec[5],sec[9]):
   name,info,other,idx,value,size=struct.unpack_from('<IBBHQQ',data,off)
   start=names[4]+name
   if data[start:start+9]!=b'abi_body_':continue
   end=data.find(b'\0',start);target=int(data[start+9:end],16)
   assert target in expected and target not in seen,hex(target)
   source=sections[idx];pos=source[4]+value-source[3]
   version,cpu,pointer,count=struct.unpack_from('<IIII',data,pos)
   assert (version,pointer,count)==(1,8,fields),(hex(target),version,pointer,count,fields)
   prefix=data[pos:pos+16+count*8]
   if layout is None:layout=prefix
   assert prefix==layout,('mixed SeCpu layout',hex(target))
   assert struct.unpack_from('<Q',data,pos+16+count*8)[0]==target
   strings=pos+24+count*8;row=expected[target]
   for i,key in enumerate(['image_sha256','runtime_sha256','source_sha256']):
    got=data[strings+i*65:strings+i*65+65]
    want=(meta['runtime_sha256'] if key=='runtime_sha256' else row[key]).encode()+b'\0'
    assert got==want,(hex(target),key)
   seen.add(target)
assert seen==set(expected),('missing ABI data',len(set(expected)-seen))
report={'status':'pass','records':len(seen),'version':1,'cpu_size':struct.unpack_from('<I',layout,4)[0],'pointer_size':8,'field_count':fields,'runtime_sha256':meta['runtime_sha256'],'all_layouts_equal':True,'all_target_image_runtime_source_hashes_match':True,'scope':'static ARM64 ELF records, no execution'}
args.report.write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report))
