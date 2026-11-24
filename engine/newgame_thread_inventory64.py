#!/usr/bin/env python3
"""Full-image static reference supplement to newgame_runtime_census64.py.

Only identifiers, addresses and structural data are output; no game bytes.
"""
import argparse,bisect,json,re,struct,sys
from pathlib import Path

from pe64 import Image
from newgame_runtime_census64 import inspect
from newgame_closure64 import MAIN_SHA,executable_sections,call_xrefs,canon
from capstone import x86
ap=argparse.ArgumentParser(description='Read-only pinned thread, synchronization and EH reference candidates; not execution.')
ap.add_argument('exe',type=Path);ap.add_argument('--census',type=Path,required=True);ap.add_argument('--out',type=Path,required=True)
args=ap.parse_args();im=Image(args.exe)
if im.sha256!=MAIN_SHA:raise SystemExit('pinned image SHA mismatch')
census=json.loads(args.census.read_text());tight=census['newgame']['functions'];broad=census['broad_candidate_bodies']['functions']
bounds={a:b for a,b,u in im.unwind_ranges()};starts=sorted(bounds)
def owner(pc):
 i=bisect.bisect_right(starts,pc)-1
 return starts[i] if i>=0 and pc<bounds[starts[i]] else None
def metadata(pc):
 f=owner(pc);return {'site':hex(pc),'function':hex(f) if f else None,'in_tight_CFG':hex(f) in tight if f else False,'in_broad_body_index':hex(f) in broad if f else False}
imports={int(s['iat'],16):d['dll']+'!'+s['name'] for d in im.imports() for s in d['symbols']}
want=('Thread','MultipleObjects','WaitForSingle','SleepEx','Fiber','APC','Timer','Tls','Fls','RaiseException','CxxThrow','FrameHandler','RtlUnwind','RtlVirtualUnwind','GetProcAddress','Semaphore','Event','CriticalSection','Mutex','Sleep','ConditionVariable','SRW')
refs={};thunks={}
for lo,data in executable_sections(im):
 for m in re.finditer(rb'\xff[\x15\x25](....)',data,re.S):
  pc=lo+m.start();iat=pc+6+struct.unpack('<i',m.group(1))[0];name=imports.get(iat)
  if name and any(s.lower() in name.lower() for s in want):
   ins=im.decode(pc)
   if ins.mnemonic not in ('call','jmp'):continue
   row=metadata(pc);row['kind']=ins.mnemonic;refs.setdefault(name,[]).append(row)
   if ins.mnemonic=='jmp':thunks[pc]=name
# Full-image direct callers of recognized import thunks are separate evidence.
for target,name in thunks.items():
 calls,_=call_xrefs(im,target)
 for pc in calls:
  row=metadata(pc);row['kind']='call-import-thunk';row['thunk']=hex(target);refs.setdefault(name,[]).append(row)
strings=[]
for m in re.finditer(rb'[ -~]{4,160}\x00',im.data):
 s=m.group()[:-1].decode('ascii')
 if re.search(r'thread|papyrus|havok|BSTaskPool|IOManager|CellLoaderTask',s,re.I):
  # Names/type descriptors only; avoid reproducing arbitrary diagnostic text.
  if len(s)<=90 and (re.match(r'^\.\?AV[^ ]+@@$',s) or re.match(r'^[A-Za-z_][A-Za-z_0-9:|!+.-]*$',s)):
   strings.append({'address':hex(im.base+m.start()),'name':s})
# LEA references to those names (registration evidence, not invocation).
byaddr={int(r['address'],16):r for r in strings}
for lo,data in executable_sections(im):
 for m in re.finditer(rb'[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d](....)',data,re.S):
  pc=lo+m.start();target=pc+7+struct.unpack('<i',m.group(1))[0]
  if target in byaddr:byaddr[target].setdefault('address_take_references',[]).append(metadata(pc))
wrappers={}
for target in (0x140a9ad70,0x140ccb9d0,0x140cebde0,0x140f20eb0):
 sites,_=call_xrefs(im,target);wrappers[hex(target)]=[metadata(pc) for pc in sites]
# Bounded local constant propagation before known creation/registration calls.
creations=[]
for name,rows in refs.items():
 if 'createthread' in name.lower() or 'beginthread' in name.lower():
  for row in rows:creations.append(dict(row,callee=name))
for target in (0x140a9ad70,0x140ccb9d0,0x140cebde0):
 for row in wrappers[hex(target)]:creations.append(dict(row,callee=hex(target),kind='direct-wrapper-call'))
argument_imports=('WaitForSingleObject','WaitForSingleObjectEx','WaitForMultipleObjects','SleepEx','SetThreadAffinityMask','SetThreadIdealProcessor','ReleaseSemaphore')
argument_sites=[dict(r,callee=name) for name,rows in refs.items() if name.split('!')[-1] in argument_imports for r in rows if r['kind']=='call']
for row in creations+argument_sites:
 if not row['function']:continue
 root=int(row['function'],16);site=int(row['site'],16);pc=root;track={}
 while pc<site:
  ins=im.decode(pc);n=ins.mnemonic;o=ins.operands;nxt=pc+ins.size
  if n in ('lea','mov') and len(o)==2 and o[0].type==x86.X86_OP_REG:
   dst=canon(ins.reg_name(o[0].reg));src=o[1];v=None
   if n=='lea' and src.type==x86.X86_OP_MEM and src.mem.base==x86.X86_REG_RIP:v=nxt+src.mem.disp
   elif n=='mov' and src.type==x86.X86_OP_IMM:v=src.imm
   elif n=='mov' and src.type==x86.X86_OP_REG:v=track.get(canon(ins.reg_name(src.reg)))
   if v is None:track.pop(dst,None)
   else:track[dst]=v
  elif n=='xor' and len(o)==2 and o[0].type==o[1].type==x86.X86_OP_REG and o[0].reg==o[1].reg:track[canon(ins.reg_name(o[0].reg))]=0
  elif n=='call':
   for r in ('rax','rcx','rdx','r8','r9','r10','r11'):track.pop(r,None)
  elif n.startswith('j') or n in ('ret','int3'):track.clear()
  else:
   for r in ins.regs_access()[1]:track.pop(canon(ins.reg_name(r)),None)
  pc=nxt
 row['local_constant_regs']={k:hex(v) for k,v in track.items() if k in ('rcx','rdx','r8','r9')}
 row['referenced_names']={k:byaddr[v]['name'] for k,v in track.items() if v in byaddr}
# Invert AMD64 MSVC RTTI for selected thread types. A COL must have signature
# 1, the exact TypeDescriptor RVA and a self-RVA resolving to its own address.
# This structural validation avoids treating arbitrary matching dwords as RTTI.
rtti=[]
sections=[]
for section in im.pe.sections:
 if section.Characteristics&0x20000000:continue
 lo=im.base+section.VirtualAddress;size=min(section.Misc_VirtualSize,section.SizeOfRawData)
 sections.append((lo,im.read(lo,size)))
selected=('BSAudioManagerThread','BSTaskManagerThread','BackgroundProcessThread','BSTaskThread',
          'ServingThread@JobListManager','JobThread@BSJobs','VMInitThread','InitTESThread',
          'IOManager','hkCpuJobThreadPool','bhkTaskletThread','LogWriteThread')
for item in strings:
 name=item['name']
 if not name.startswith('.?AV') or not any(n in name for n in selected):continue
 td=int(item['address'],16)-16;want=struct.pack('<I',td-im.base)
 for lo,data in sections:
  off=0
  while True:
   off=data.find(want,off)
   if off<0:break
   col=lo+off-12;off+=1
   try:
    h=struct.unpack('<6I',im.read(col,24))
    if h[0]!=1 or h[3]!=td-im.base or h[5]!=col-im.base:continue
   except (ValueError,struct.error):continue
   colptr=struct.pack('<Q',col)
   for vlo,vdata in sections:
    pos=0
    while True:
     pos=vdata.find(colptr,pos)
     if pos<0:break
     address=vlo+pos+8;pos+=1
     if address%8:continue
     methods=[]
     for j in range(16):
      target=struct.unpack('<Q',im.read(address+8*j,8))[0]
      if not im.executable(target):break
      methods.append({'slot':j,'target':hex(target)})
     bases=[]
     chd=struct.unpack('<4I',im.read(im.base+h[4],16))
     if chd[2]<=128:
      for j in range(chd[2]):
       bd=im.base+struct.unpack('<I',im.read(im.base+chd[3]+4*j,4))[0]
       btd=im.base+struct.unpack('<I',im.read(bd,4))[0]
       bname=im.read(btd+16,160).split(b'\x00',1)[0].decode('ascii',errors='replace')
       bases.append(bname)
     if methods:rtti.append({'name':name,'bases':bases,'type_descriptor':hex(td),'COL':hex(col),
                            'object_offset':h[1],'vtable':hex(address),'methods':methods})
vtables={int(r['vtable'],16):r for r in rtti}
for lo,data in executable_sections(im):
 for m in re.finditer(rb'[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d](....)',data,re.S):
  pc=lo+m.start();target=pc+7+struct.unpack('<i',m.group(1))[0]
  if target in vtables:vtables[target].setdefault('code_address_takes',[]).append(metadata(pc))
# These are callback candidates recovered from the validated primary vtables,
# not arbitrary vtable slot guesses: BSThread entry 0x140ccbbc0 tail-calls
# 0x140cd2840, whose dispatch at 0x140cd287a invokes object vtable slot 1.
profiles=[]
thread_types=('BSAudioManagerThread','BSTaskManagerThread','BackgroundProcessThread',
              'ServingThread@JobListManager','JobThread@BSJobs','VMInitThread','InitTESThread','LogWriteThread')
for row in rtti:
 if row['object_offset'] or not any(n in row['name'] for n in thread_types):continue
 target=next((int(m['target'],16) for m in row['methods'] if m['slot']==1),None)
 if target is None:continue
 walk=inspect(im,[target],3,8192)
 profiles.append({'name':row['name'],'vtable':row['vtable'],'callback_candidate':hex(target),
                  'function_candidates':len(walk['functions']),'instruction_sites':walk['unique_instruction_sites'],
                  'sync_import_sites':walk['sync_imports'],'eh_import_sites':walk['eh_imports'],
                  'family_counts':walk['requested_family_counts'],'lifter_rejections':walk['lifter_rejections'],
                  'lifter_explicit_stops':walk['lifter_explicit_stops'],
                  'unresolved_indirect_count':walk['unresolved_indirect_count'],'limits':walk['limits']})
result={'image_sha256':im.sha256,'method':'full executable-section byte-pattern candidates validated by Capstone, import slots, unwind containment; name LEAs and creation-call constant dataflow','static_only':True,'capstone_version':__import__('capstone').__version__,
        'tool_sha256':__import__('hashlib').sha256(Path(__file__).read_bytes()).hexdigest(),'import_reference_candidates':refs,'creation_wrapper_callers':wrappers,'creation_candidates':creations,'synchronization_argument_candidates':argument_sites,'thread_system_names':strings,'rtti_thread_vtables':rtti,'thread_callback_profiles':profiles,'limits':['Byte pattern validation does not prove instruction alignment or reachability.','Local propagation clears at branch/call and does not solve general dataflow.','Type/name references identify systems, not worker creation or execution order.','Dynamically resolved APIs and script/ESM callbacks remain outside this scan.']}
result['absent_PE_import_names']=[n for n in ('CreateFiber','CreateFiberEx','ConvertThreadToFiber','SwitchToFiber','QueueUserAPC','CreateWaitableTimerA','CreateWaitableTimerW','SetWaitableTimer','CreateTimerQueueTimer','SetTimer','RtlUnwind','RtlUnwindEx') if not any(v.endswith('!'+n) for v in imports.values())]
args.out.write_text(json.dumps(result,indent=1)+'\n')
print(json.dumps({'imports':{k:len(v) for k,v in refs.items()},'creation_candidates':len(creations),'names':len(strings)}))
