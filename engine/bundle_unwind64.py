"""Check/repair centered Android bundle unwind index; never changes code bytes."""
from pathlib import Path
import argparse,json,struct
p=argparse.ArgumentParser();p.add_argument('--repair',action='store_true');p.add_argument('--elf',type=Path,required=True);p.add_argument('--report',type=Path,required=True);a=p.parse_args()
elf=a.elf
def check(rows,header_addr,frame,frame_addr,executable,require_order=True):
 previous=-1;seen=set()
 for pc_rel,fde_rel in rows:
  pc=header_addr+pc_rel;fde=header_addr+fde_rel;offset=fde-frame_addr
  assert fde not in seen,'duplicate FDE';seen.add(fde)
  if require_order:assert pc>=previous,'unsorted unwind index'
  previous=pc
  assert 0<=offset<=len(frame)-16,'FDE outside frame section'
  length,cie_rel=struct.unpack_from('<II',frame,offset)
  assert length>=12 and offset+4+length<=len(frame),'invalid FDE size'
  cie=offset+4-cie_rel
  assert 0<=cie<offset and struct.unpack_from('<I',frame,cie+4)[0]==0,'invalid CIE'
  # All retained C compiler inputs use DWARF v1 zR with pcrel/sdata4 addresses.
  assert frame[cie+8:cie+12]==b'\x01zR\x00','unsupported CIE augmentation'
  cursor=cie+12
  for _ in range(3):
   while frame[cursor]&128:cursor+=1
   cursor+=1
  assert frame[cursor:cursor+2]==b'\x01\x1b','unsupported FDE encoding'
  start,extent=struct.unpack_from('<iI',frame,offset+8)
  assert fde+8+start==pc,'FDE start differs from index'
  assert extent>0 and any(lo<=pc and pc+extent<=hi for lo,hi in executable),'FDE outside executable segments'
 return len(seen)
with elf.open('r+b' if a.repair else 'rb') as f:
 h=f.read(64);assert h[:6]==b'\x7fELF\x02\x01'
 phoff,shoff=struct.unpack_from('<QQ',h,32);phsize,phnum,shsize,shnum,st=struct.unpack_from('<HHHHH',h,54)
 f.seek(phoff);ph=[struct.unpack('<IIQQQQQQ',f.read(phsize)) for _ in range(phnum)]
 executable=[(x[3],x[3]+x[6]) for x in ph if x[0]==1 and x[1]&1]
 f.seek(shoff);ss=[struct.unpack('<IIQQQQIIQQ',f.read(shsize)) for _ in range(shnum)]
 f.seek(ss[st][4]);names=f.read(ss[st][5]);sections={names[s[0]:].split(b'\0')[0].decode():s for s in ss}
 hdr=sections['.eh_frame_hdr'];frame_sec=sections['.eh_frame'];f.seek(hdr[4]);data=f.read(hdr[5]);assert data[:4]==b'\x01\x1b\x03\x3b'
 frame_ptr,count=struct.unpack_from('<iI',data,4);assert hdr[3]+4+frame_ptr==frame_sec[3] and len(data)==12+count*8
 rows=list(struct.iter_unpack('<ii',data[12:]));f.seek(frame_sec[4]);frame=f.read(frame_sec[5]);check(rows,hdr[3],frame,frame_sec[3],executable,False)
 sorted_rows=sorted(rows,key=lambda x:hdr[3]+x[0]);changed=rows!=sorted_rows
 if changed:
  assert a.repair,'unwind index needs signed-address sorting'
  f.seek(hdr[4]+12);f.write(b''.join(struct.pack('<ii',*x) for x in sorted_rows));f.flush();rows=sorted_rows
 check(rows,hdr[3],frame,frame_sec[3],executable)
 # Count the real CIE/FDE stream independently of its index.
 offset=0;fde_count=0
 while offset<len(frame):
  length=struct.unpack_from('<I',frame,offset)[0]
  if length==0:assert not any(frame[offset:]);break
  assert length!=0xffffffff and offset+length+4<=len(frame)
  fde_count+=struct.unpack_from('<I',frame,offset+4)[0]!=0;offset+=length+4
 assert fde_count==count,'FDE/index count mismatch'
 mutants=[]
 for name,mutant in [('unsorted-index',[rows[1],rows[0],*rows[2:]]),('wrong-FDE-start',[(rows[0][0]+4,rows[0][1]),*rows[1:]])]:
  try:check(mutant,hdr[3],frame,frame_sec[3],executable)
  except AssertionError:mutants.append(name)
  else:raise AssertionError('unwind mutant survived: '+name)
 r={'status':'pass','FDE_records':count,'index_order':'ascending decoded absolute PC','all_FDE_starts_and_executable_ranges_match':True,'CIE_profile':'v1 zR pcrel sdata4','sorted_index_repaired_this_run':changed,'mutants_killed':mutants,'scope':'static ELF metadata; no native execution'}
 a.report.write_text(json.dumps(r,indent=2)+'\n');print(json.dumps(r))
