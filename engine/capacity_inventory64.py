#!/usr/bin/env python3
"""Reproducible source index of SE64 provider storage/budget declarations.

This is an index, not an inference of Windows limits, execution coverage or
peak demand. Protocol-size arrays are retained and labelled for review.
Third-party implementations, tests and historical generated probes are excluded.
The reviewed inventory and demand comparisons are in docs/SE64-CAPACITY.md.
"""
import argparse,json,re,hashlib
from pathlib import Path
KEY=re.compile(r'(?:MAX|CAP|CEILING|LIMIT|SLOTS|ENTRIES|BYTES|REGIONS|CLASSES|STRIDE|HASH|MODULES|FRAMES|BUFFERS|VOICES|EFFECTS|SENDS|OPERATIONS|SOCKETS|ACTIONS|CALLBACKS|TRACE|PAGES|THREADS|KEYS|VALUES|NAME_UNITS|OBJECTS|SPANS|TABLE|WINDOWS|UNITS|WORDS|COUNT|WIDTH|HEIGHT|LENGTH|STACK|ARENA|SIZE)',re.I)
ARRAY=re.compile(r'\b(?:const\s+|static\s+|_Thread_local\s+|unsigned\s+|signed\s+)*([A-Za-z_]\w*)\s*[*&]?\s+([A-Za-z_]\w*)\s*((?:\[[A-Za-z_0-9+* ()<>x]+\])+)(?=\s*[,;={])')

def inventory(root):
 files=list(root.glob('*.h'))
 files += [root/n for n in ('child_pool_probe.py','pool_main_probe.py','prepare_pool_probe.py','body_driver64.py','body_bundle64.py','native_audio64.c','native_window_sdl.c','xaudio27_api.c','xwma_native64.c','bink1_native64.c')]
 for folder in ('input','d3d11','android'):
  files.extend(p for p in (root/folder).rglob('*') if p.suffix in ('.h','.hpp','.c','.cpp') and not any(x in str(p.relative_to(root)).lower() for x in ('/check_','/test_','/bench','/third_party/')))
 entries=[];seen=set();sources=[]
 for p in sorted(set(files)):
  if not p.is_file() or p.name.startswith(('check_','vmstress_replay')):continue
  rel=str(p.relative_to(root));raw=p.read_bytes();s=raw.decode(errors='replace');sources.append({'path':rel,'sha256':hashlib.sha256(raw).hexdigest()})
  def add(kind,name,value,offset):
   line=s.count('\n',0,offset)+1;key=(rel,line,kind,name)
   if key in seen:return
   seen.add(key);entries.append({'file':rel,'line':line,'kind':kind,'name':name,'declaration':value.strip()})
  # Macro constants and complete enum members, including non-leading members.
  for m in re.finditer(r'^\s*#define\s+(\w+)([^\n]*)',s,re.M):
   if KEY.search(m[1]) and not m[2].startswith('(') and m[2].strip():add('constant',m[1],m.group(0),m.start())
  for group in re.finditer(r'\benum\s*(?:\w+\s*)?\{([^}]+)\}',s):
   for m in re.finditer(r'\b(\w+)\s*=\s*([^,\n]+)',group[1]):
    if KEY.search(m[1]):add('constant',m[1],m.group(0),group.start(1)+m.start())
  for m in re.finditer(r'\b(?:static\s+)?(?:constexpr|const)\s+(?:unsigned|uint\d+_t|size_t)\s+(\w+)\s*=\s*([^;]+);',s):
   if KEY.search(m[1]):add('constant',m[1],m.group(0),m.start())
  for m in ARRAY.finditer(s):
   dims=m[3]
   if m[1] in ('return','else','case','goto'):continue
   if re.search(r'\b\d+\b',dims) or KEY.search(dims):add('fixed_storage_or_ABI',m[2],m.group(0),m.start())
 result={'schema':1,'scope':'SE64 provider headers, native providers, input/D3D11/Android sources; excludes tests, third-party and historical probe generators. Fixed ABI arrays are not assumed to be artificial caps. Source index, not execution evidence.','sources':sources,'declarations':entries}
 review_path=root/'docs/SE64-CAPACITY-REVIEW.json'
 if review_path.is_file():
  raw=review_path.read_bytes();review=json.loads(raw);by_file={}
  for group in review['groups']:
   for file in group['files']:by_file.setdefault(file,[]).append(group['id'])
  classifications={
   ('vm64.h','SE_VM_MAX'):'allocation_hint_not_reservation_limit',('vm64.h','SE_VM_SPANS'):'allocation_hint_not_span_limit',
   ('semaphore.h','SE_SEM_MAX'):'inline_storage_not_live_object_limit',('semaphore.h','objects'):'inline_storage_with_stable_overflow',
   ('global_moveable64.h','SE_GMEM64_CAPACITY'):'inline_storage_not_live_object_limit',('global_moveable64.h','blocks'):'inline_storage_with_stable_overflow',
   ('istream_hglobal64.h','SE_ISTREAM64_MAX'):'inline_storage_not_live_object_limit',('istream_hglobal64.h','items'):'inline_storage_with_stable_overflow',
   ('object_names64.h','SE_NAMES_MAX'):'inline_storage_not_live_object_limit',('object_names64.h','entries'):'inline_storage_with_stable_overflow',
   ('dynamic_tls.h','SE_DTLS_MAX'):'initial_row_and_prefix_snapshot_width',('dynamic_tls.h','SE_DTLS_WINDOWS_INDEXES'):'documented_Windows_API_index_limit',
   ('dynamic_tls.h','active'):'documented_Windows_API_index_metadata',('dynamic_tls.h','generation'):'documented_Windows_API_index_metadata',
   ('find_file64.h','SE_FIND64_MAX'):'initial_search_vector_size',('find_file64.h','SE_FIND64_ENTRIES'):'initial_snapshot_vector_size',
   ('x87_64.h','se_x87_bank'):'inline_owner_storage_with_stable_overflow',('x87_64.h','r'):'architectural_x87_register_count',
   ('file_copy64.h','bytes'):'streaming_chunk_not_file_size_limit',
   ('file_async64.h','SE_FILE_ASYNC_MAX64'):'initial_growable_record_size',('apc64.h','SE_APC_CAP64'):'initial_growable_queue_size',
   ('stdio_posprintf64.h','SE_PIO64_ARGMAX'):'documented_UCRT_argument_limit',
   ('native_audio64.h','SE_AUDIO_LIMIT'):'status_code_not_capacity',('xwma_native64.h','SE_XWMA_LIMIT'):'status_code_not_capacity',
   ('d3d11/guest_bridge.hpp','buffers'):'preferred_proxy_identities_not_buffer_count_ceiling',
   ('formatmessage64.h','SE_FM_MAX_WIDTH_MASK'):'API_width_bitmask_not_width_ceiling',
   ('thread_exits64.h','SE_TLEXIT_MAX'):'legacy_synthetic_contract_not_active_UCRT_route',('thread_exits64.h','SE_TLEXIT_THREADS'):'legacy_synthetic_contract_not_active_UCRT_route',
  }
  classified=0
  for entry in entries:
   entry['review_groups']=by_file.get(entry['file'],[])
   entry['semantic_classification']=classifications.get((entry['file'],entry['name']),'unclassified_source_declaration')
   entry['last_stop_seen']=None
   classified+=entry['semantic_classification']!='unclassified_source_declaration'
  result['review']={'path':'docs/SE64-CAPACITY-REVIEW.json','sha256':hashlib.sha256(raw).hexdigest(),'groups':len(review['groups']),'ranked_audit_items':len(review['audit_items']),'watch_items':len(review['watch_items']),'individually_classified_declarations':classified,'unclassified_declarations':len(entries)-classified,'complete_semantic_audit':False,'last_stop_seen':'null means no owned original-run observation; static declarations are not peak demand or coverage'}
 return result

def main():
 parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--root',type=Path,default=Path(__file__).resolve().parent);parser.add_argument('--output',type=Path,default=None);args=parser.parse_args();value=inventory(args.root)
 output=args.output or args.root/'docs/SE64-CAPACITY-INVENTORY.json';output.parent.mkdir(parents=True,exist_ok=True);output.write_text(json.dumps(value,indent=2)+'\n');print(json.dumps({'sources':len(value['sources']),'declarations':len(value['declarations']),'output':str(output)}))
if __name__=='__main__':main()
