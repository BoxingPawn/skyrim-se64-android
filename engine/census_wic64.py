#!/usr/bin/env python3
"""Read-only, hash-pinned WIC census; emits metadata, never original bytes.
Direct branches are candidates validated against decoded instruction boundaries
when the caller has .pdata. Indirect reachability and execution timing remain
open. Usage: python census_wic64.py ORIGINAL_EXE [receipt.json].
"""
import bisect,json,struct,sys,uuid
from pe64 import Image
SHA='9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
ROOTS={0x140e5cb00:'pixel_bits_helper',0x140e5cc30:'factory_accessor',0x140e62330:'metadata_memory',0x140e624c0:'metadata_file',0x140e625c0:'load_memory',0x140e627d0:'load_file',0x140e62970:'save_memory_single',0x140e62aa0:'save_memory_many',0x140e62c10:'save_file_single',0x140e62ce0:'save_file_many',0x140e63110:'decode_many',0x140e63510:'decode_single',0x140e63000:'metadata_basic',0x140e636d0:'format_guid_map',0x140e63820:'encode_frame',0x140e63bc0:'encode_many',0x140e63da0:'encode_single',0x140e4a310:'engine_load_image',0x140e4ac10:'engine_load_image_upload',0x140e4a9e0:'engine_capture_subrect',0x140e4f210:'engine_capture_texture',0x140e4a910:'engine_capture_view',0x140e4a960:'engine_capture_target',0x140655470:'engine_numbered_capture'}
FACTORY={3:'CreateDecoderFromFilename',4:'CreateDecoderFromStream',6:'CreateComponentInfo',8:'CreateEncoder',10:'CreateFormatConverter',11:'CreateBitmapScaler',14:'CreateStream',20:'CreateBitmapFromMemory'}
def census(path):
 img=Image(path)
 if img.sha256!=SHA:raise ValueError('wrong private original SHA')
 ranges=sorted(img.unwind_ranges());starts=[r[0] for r in ranges];boundary_cache={}
 def containing(a):
  i=bisect.bisect_right(starts,a)-1
  return ranges[i][:2] if i>=0 and a<ranges[i][1] else None
 def boundary(a):
  r=containing(a)
  if not r:return False
  if r not in boundary_cache:boundary_cache[r]={i.address for i in img.decoder.disasm(img.read(r[0],r[1]-r[0]),r[0])}
  return a in boundary_cache[r]
 direct=[]
 for lo,hi in img.code:
  data=img.read(lo,hi-lo)
  for i in range(len(data)-5):
   if data[i] not in (0xe8,0xe9):continue
   dest=lo+i+5+struct.unpack_from('<i',data,i+1)[0]
   if dest not in ROOTS:continue
   r=containing(lo+i)
   direct.append({'site':hex(lo+i),'target':hex(dest),'target_role':ROOTS[dest],'caller':hex(r[0]) if r else None,'instruction_boundary_verified':boundary(lo+i)})
 ptrs=[]
 for a in ROOTS:
  b=struct.pack('<Q',a);at=img.data.find(b)
  while at>=0:
   va=img.base+at
   if not img.executable(va):ptrs.append({'cell':hex(va),'target':hex(a),'role':ROOTS[a]})
   at=img.data.find(b,at+1)
 # Follow local branches rather than treating the first .pdata fragment as
 # a complete function. No bytes/disassembly are serialized in this receipt.
 def cfg(root):
  pending=[root];seen={}
  while pending and len(seen)<5000:
   a=pending.pop()
   while a not in seen and abs(a-root)<8192 and len(seen)<5000:
    ins=img.decode(a);seen[a]=ins
    if ins.mnemonic in ('ret','int3','ud2'):break
    if ins.mnemonic.startswith('j'):
     if ins.op_str.startswith('0x'):
      t=int(ins.op_str,16)
      if ins.mnemonic=='jmp':a=t;continue
      pending.append(t)
     elif ins.mnemonic=='jmp':break
    a+=ins.size
  return seen
 metadata=[]
 roles={0x140e6306c:('IWICBitmapFrameDecode','GetSize'),0x140e63093:('IWICBitmapDecoder','GetFrameCount'),0x140e630ad:('IWICBitmapFrameDecode','GetPixelFormat')}
 for site,ins in sorted(cfg(0x140e63000).items()):
  if ins.mnemonic=='call' and site in roles:
   operand=ins.operands[0]
   metadata.append({'site':hex(site),'interface':roles[site][0],'method':roles[site][1],'vtable_slot':operand.mem.disp//8})
 codecs=[]
 for index in range(1,8):
  case=img.base+struct.unpack('<I',img.read(0x140e5c9d0+(index-1)*4,4))[0]
  ins=img.decode(case)
  if ins.mnemonic!='lea' or 'rax' not in ins.op_str:raise ValueError('unexpected WIC codec case')
  guid_va=ins.address+ins.size+ins.operands[1].mem.disp
  codecs.append({'codec_id':index,'guid':str(uuid.UUID(bytes_le=img.read(guid_va,16)))})
 # All GUIDs from the original DXGI->WIC map; addresses/names only.
 formats=[]
 table=0x140e5ca53+7+0x11cfcc6
 for i in range(17):
  g=img.read(table+i*20,16);f=struct.unpack('<I',img.read(table+i*20+16,4))[0]
  formats.append({'dxgi':f,'wic_guid':str(uuid.UUID(bytes_le=g))})
 return {'original_sha256':img.sha256,'factory_accessors':['0x140e5cb00','0x140e5cc30'],'cocreate_sites':['0x140e5cb3e','0x140e5cc60'],'cached_factory_global':'0x14328e148','factory_vtable_slots':FACTORY,'roots':{hex(k):v for k,v in ROOTS.items()},'direct_references':direct,'noncode_pointer_references':ptrs,'dxgi_pixel_map':formats,'codec_map':codecs,'metadata_helper_methods':metadata,'engine_format_dispatch':{'0':'WIC BMP','1':'WIC JPEG','2':'original TGA encoder (no WIC)','3':'WIC PNG','4':'original DDS encoder (no WIC)'},'limitations':['Static references are not execution coverage.','Unwind ranges omit leaf routines; unverified raw candidates are explicitly labelled.','Main-menu/save/Creation-Club timing has no dynamic observation.','Method-role mapping is documented separately in docs-wic64.md.']}
if __name__=='__main__':
 result=census(sys.argv[1]);blob=json.dumps(result,indent=2)+'\n'
 if len(sys.argv)>2:open(sys.argv[2],'w').write(blob)
 print(json.dumps({'direct_references':len(result['direct_references']),'noncode_pointer_references':len(result['noncode_pointer_references']),'validated':sum(x['instruction_boundary_verified'] for x in result['direct_references']),'original_sha256':result['original_sha256']}))
