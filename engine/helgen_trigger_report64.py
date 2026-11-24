"""Summarize private readonly snapshots without mistaking polling for coverage.

No original image/data, native process, guest methods or guest writes are used.
The JSON schemas are emitted by the Helgen21 private observer. Raw capture fields
remain private; the report contains only selected observations and limitations.
"""
import argparse,json,math
from pathlib import Path

TARGET=0x84058
HORSE=0x654e1
CENTER=(21456.556640625,-79366.0390625,8841.4033203125)
EXTENTS=(675.8828125,96.0546875,174.1435546875)
YAW=4.7773756980896

def number(value):
 if isinstance(value,int):return value
 if isinstance(value,str):return int(value,16)
 raise ValueError('expected full-width integer or hexadecimal string')

def records(path):
 with Path(path).open() as f:
  for line in f:
   if line.strip():yield json.loads(line)

def handle_form(value):
 h=number(value)
 if h>>32!=0xffff:raise ValueError('outside observed original form-handle profile')
 return h&0xffffffff

def bounds_distance(point):
 # Enclosing world AABB of a zero-X/Y-rotation box. This is origin geometry,
 # not a collision-shape overlap test or a proof of continuous motion.
 c,s=abs(math.cos(YAW)),abs(math.sin(YAW))
 half=(c*EXTENTS[0]+s*EXTENTS[1],s*EXTENTS[0]+c*EXTENTS[1],EXTENTS[2])
 gap=[max(0,abs(p-q)-r) for p,q,r in zip(point,CENTER,half)]
 return math.sqrt(sum(v*v for v in gap))

def summarize(snapshots,listeners,actor_reference=HORSE):
 selected_actor=number(actor_reference)
 if not 0<=selected_actor<=0xffffffff:raise ValueError("reference form outside DWORD")
 first15=None;first20=None;first_form=None;closest=None;trajectory=[];frames=[];progress=[]
 for d in snapshots:
  flags=d.get('quest',{}).get('stage_flags',{});utc=d['utc']
  if flags.get('15',0)&1 and (first15 is None or utc<first15):first15=utc
  if flags.get('20',0)&1 and (first20 is None or utc<first20):first20=utc
  for a in d.get('actors',[]):
   form=number(a['form'])
   if form==TARGET and (first_form is None or utc<first_form):first_form=utc
   if form!=selected_actor:continue
   p=a['position']
   if len(p)!=3 or not all(math.isfinite(x) for x in p):continue
   row={'utc':utc,'position':p,'distance_to_plugin_enclosing_aabb':bounds_distance(p),'stage15_done':bool(flags.get('15',0)&1),'stage20_done':bool(flags.get('20',0)&1),'frame_context':d.get('frame_context')}
   trajectory.append(row)
   if closest is None or row['distance_to_plugin_enclosing_aabb']<closest['distance_to_plugin_enclosing_aabb']:closest=row
  stack_addresses={number(s['address']):s for s in d.get('stacks',[]) if s.get('address')}
  for stack in d.get('stacks',[]):
   if stack.get('map')!='all_running':continue
   for f in stack.get('chain',[]):
    if (f.get('object') or '').lower()!='defaultsetstagetrigspecificactor' or (f.get('name') or '').lower()!='ontriggerenter':continue
    variables={v['label']:v for v in f.get('variables_candidate',[])}
    try:self_form=handle_form(variables['self']['handle20_candidate'])
    except (ValueError,KeyError):continue
    if self_form!=TARGET:continue
    try:arg=handle_form(variables['arg0']['handle20_candidate'])
    except (ValueError,KeyError):arg=None
    frames.append({'utc':utc,'id':stack['id'],'state_candidate':stack['state_candidate'],'actor_form_candidate':hex(arg) if arg is not None else None,'horse_argument_candidate':arg==selected_actor,'ip_candidate':f.get('ip_candidate')})
    if arg==selected_actor:
     row={'utc':utc,'id':stack['id'],'state_candidate':stack['state_candidate'],'ip_candidate':f.get('ip_candidate'),'packed_call_name_candidate':f.get('packed_call_name_candidate',{}).get('name'),'chain_candidate':[{'object':q.get('object'),'name':q.get('name'),'ip_candidate':q.get('ip_candidate')} for q in stack.get('chain',[])]}
     for prop in variables.get('self',{}).get('script_properties_candidate',[]):
      try:quest_form=handle_form(prop['object_handle20_candidate'])
      except (ValueError,KeyError):continue
      if quest_form!=0x3372b or not prop.get('object_lock18_candidate'):continue
      lock=number(prop['object_lock18_candidate'])&~1;owner=stack_addresses.get(lock)
      row['quest_lock_pointer_candidate']=hex(lock)
      if owner:
       row['quest_lock_owner_id_candidate']=owner['id'];row['quest_lock_owner_chain_candidate']=[{'object':q.get('object'),'name':q.get('name'),'ip_candidate':q.get('ip_candidate')} for q in owner.get('chain',[])]
     key={k:v for k,v in row.items() if k!='utc'}
     if not progress or {k:v for k,v in progress[-1].items() if k!='utc'}!=key:progress.append(row)

 first_listener=None;contacts=[];pending=[];target_rows=0
 for d in listeners:
  utc=d['utc']
  for listener in d.get('listeners',[]):
   for e in listener.get('entries',[]):
    owner=e.get('owner',{})
    if not owner.get('form') or number(owner['form'])!=TARGET or e.get('owner_error'):continue
    target_rows+=1
    if first_listener is None or utc<first_listener:first_listener=utc
    for value in e.get('events_storage_candidate',{}).get('members_candidate',[]):
     if number(value['low32'])!=selected_actor:continue
     contacts.append({'utc':utc,'entry':e['address'],'raw64':value['raw64'],'physics':{k:v for k,v in e.get('physics',{}).items() if 'private' not in k},'contact_array':e.get('contacts_array_candidate')})
    for event in e.get('event_list_candidate',{}).get('observed',[]):
     ref=event.get('resolved_reference_candidate') or {}
     if not ref.get('form') or number(ref['form'])!=selected_actor or not ref.get('identity_matches'):continue
     pending.append({'utc':utc,'handle_low32':event['low32'],'resolved_form':ref['form'],'high32_candidate':event.get('high32'),'previous_matches':event.get('previous_matches')})
 trajectory.sort(key=lambda r:r['utc']);frames.sort(key=lambda r:r['utc']);contacts.sort(key=lambda r:r['utc']);pending.sort(key=lambda r:r['utc'])
 return {'selected_actor_reference':hex(selected_actor),'selected_actor_profile':'caller-selected reference; ActorBase qualification requires separate evidence','schema':'se64-helgen-trigger-observation-summary-v2','horse_handler_progress_candidates':progress,'first_observed_stage15_done':first15,'first_observed_stage20_done':first20,'first_observed_trigger_form':first_form,'first_observed_reachable_trigger_entry':first_listener,'reachable_trigger_samples':target_rows,'horse_cached_contact_samples':len(contacts),'first_horse_cached_contacts':contacts[:4],'horse_queued_event_candidate_samples':len(pending),'first_queued_event_candidates':pending[:4],'matching_trigger_frame_candidate_samples':len(frames),'matching_horse_frame_candidate_samples':sum(r['horse_argument_candidate'] for r in frames),'first_matching_horse_frames':[r for r in frames if r['horse_argument_candidate']][:4],'observed_trigger_argument_candidates':sorted({r['actor_form_candidate'] for r in frames if r['actor_form_candidate']}),'closest_sampled_horse_origin':closest,'horse_trajectory':trajectory,'limits':['Polling cannot prove that an event never existed or was never processed.','Object-handle/frame/event payload fields retain their independently stated layout limits.','Plugin enclosing AABB/origin geometry is not a full horse-shape narrowphase test.','Snapshots are racy and do not establish a concurrent CPU oracle or coverage.'],'coverage_proved':False,'original_stage_override_used':False,'android_verified':False}

def main():
 p=argparse.ArgumentParser();p.add_argument('snapshots');p.add_argument('listeners');p.add_argument('--out',required=True);p.add_argument('--actor-reference',type=lambda s:int(s,0),default=HORSE);a=p.parse_args();r=summarize(records(a.snapshots),records(a.listeners),a.actor_reference);Path(a.out).write_text(json.dumps(r,indent=2)+'\n');print(json.dumps({k:v for k,v in r.items() if k not in ('horse_trajectory','limits')}))

if __name__=='__main__':main()
