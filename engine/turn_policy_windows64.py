"""Native original-run A/B windows. Read-only; counters are not a CPU oracle."""
from pathlib import Path
import json,re,bisect,statistics,hashlib,sys

def file_sha(p):
 with p.open('rb')as f:return hashlib.file_digest(f,'sha256').hexdigest()

def fields(s):return dict(re.findall(r'(\w+)=([^ ]+)',s))
def load(path):return [json.loads(s)for s in path.read_text().splitlines()]if path.exists()else[]
def delta(a,b,keys):
 d={k:b[k]-a[k]for k in keys}
 if any(v<0 for v in d.values()):raise ValueError('counter reset')
 return d

def summarize(p,guard=10):
 observations=load(p/'observations.jsonl');native=load(p/'native-counts.jsonl');steps=load(p/'steps.jsonl');windows=[];groups=[];events=[];current=None
 for x in observations:
  line=x.get('line','');t=x['monotonic_ns']
  if line.startswith('turn_policy_window '):
   f=fields(line);w=dict(segment=int(f['segment']),active=f['active'],now=int(f['now_ns']))
   if windows and(w['segment']<=windows[-1]['segment']or w['now']<=windows[-1]['now']):raise ValueError('policy clock/order reset')
   windows.append(w)
  if line.startswith('script_event_observed '):
   f=fields(line)
   if f.get('event')in('menu_show','menu_hide'):events.append((t,f['event'],f.get('menu')))
  if line.startswith('turn_profile '):
   rows={int(tid):dict(held=int(h),wait=int(w),entries=int(n))for tid,h,w,n in re.findall(r'tid(\d+)=held(\d+)ms/wait(\d+)ms/n(\d+)',line)}
   current=dict(time=t,rows=rows,latency={});groups.append(current)
  if line.startswith('turn_latency ')and current:
   f=fields(line);tid=int(f.pop('tid'));policy=f.pop('policy');row={k:int(v)for k,v in f.items()};row['policy']=policy;current['latency'][tid]=row
 groups=[g for g in groups if g['rows']and set(g['rows'])==set(g['latency'])]
 if any(b['monotonic_ns']<=a['monotonic_ns']for a,b in zip(native,native[1:])):raise ValueError('native clock reset')
 if any(b['present_count']<a['present_count']for a,b in zip(native,native[1:])):raise ValueError('Present counter reset')
 def phase(t):
  main=False;loading=False;evermain=False
  for ts,event,name in events:
   if ts>t:break
   if name=='MainMenu':main=event=='menu_show';evermain=True
   if name=='LoadingMenu':loading=event=='menu_show'
  return 'MainMenu-observed'if main else('new-game-loading-observed'if evermain else'startup-loading-observed')if loading else'post-loading-unclassified'if evermain else'pre-menu-unclassified'
 out=[];rejected=[]
 for w,nxt in zip(windows,windows[1:]):
  begin=w['now']+int(guard*1e9);end=nxt['now']-int(guard*1e9)
  if nxt['segment']!=w['segment']+1:rejected.append(dict(segment=w['segment'],reason='missing boundary'));continue
  ph=phase(begin)
  if phase(end)!=ph or any(begin<t<end and name in('MainMenu','LoadingMenu')for t,e,name in events):rejected.append(dict(segment=w['segment'],reason='menu phase transition'));continue
  ns=[x for x in native if begin<=x['monotonic_ns']<=end]
  gs=[x for x in groups if begin<=x['time']<=end];ss=[x for x in steps if begin<=x['monotonic_ns']<=end]
  if len(ns)<2 or(ns[-1]['monotonic_ns']-ns[0]['monotonic_ns'])<60e9:rejected.append(dict(segment=w['segment'],reason='insufficient native span'));continue
  a,b=ns[0],ns[-1];duration=(b['monotonic_ns']-a['monotonic_ns'])/1e9;dd=delta(a,b,['present_count','d3d11_ns','present_ns']);r=dict(segment=w['segment'],policy=w['active'],phase=ph,native_span_s=duration,begin_ns=a['monotonic_ns'],end_ns=b['monotonic_ns'],presents=dd['present_count'],Presents_per_s=dd['present_count']/duration,wrapped_frames_per_min=60*dd['present_count']/duration,D3D11_wrapped_wall_fraction=dd['d3d11_ns']/1e9/duration,Present_wrapped_wall_fraction=dd['present_ns']/1e9/duration)
  if len(gs)>1:
   a,b=gs[0],gs[-1];span=(b['time']-a['time'])/1e9;rows=[]
   identities={}
   if ss:
    for c in ss[-1]['children']:identities[c['native_tid']]=dict(slot=c['index'],guest_id=c['id'],start=c['start'],parameter=c['parameter'],mixer=c['mixer'])
    identities[ss[-1]['main']['native_tid']]=dict(role='registered main')
   for tid in sorted(set(a['rows'])&set(b['rows'])):
    z=delta(a['rows'][tid],b['rows'][tid],['held','wait','entries']);x=a['latency'][tid];y=b['latency'][tid];lat=delta(x,y,['held_for_main_ns','handoff_ns','wake_ns','wake_entries']);row=dict(tid=tid,is_main=bool(y['main']),identity=identities.get(tid,{'role':'exited/unmapped native identity'}),held_s=z['held']/1000,completed_queue_s=z['wait']/1000,admissions=z['entries'],held_while_main_queued_s=lat['held_for_main_ns']/1e9,mean_handoff_us=lat['handoff_ns']/z['entries']/1000 if z['entries']else None,known_native_returns=lat['wake_entries'],mean_native_return_to_run_us=lat['wake_ns']/lat['wake_entries']/1000 if lat['wake_entries']else None,cumulative_queue_max_ms=y['queue_max_ns']/1e6,cumulative_native_return_max_ms=y['wake_max_ns']/1e6);rows.append(row)
   r.update(turn_span_s=span,threads=sorted(rows,key=lambda z:-z['held_while_main_queued_s']),main=next((x for x in rows if x['is_main']),None))
  if len(ss)>1:
   a,b=ss[0],ss[-1];span=(b['monotonic_ns']-a['monotonic_ns'])/1e9;old={(c['index'],c['id'],c['start'],c['parameter'],c['native_tid']):c for c in a['children']};total=0;rates=[]
   for c in b['children']:
    k=(c['index'],c['id'],c['start'],c['parameter'],c['native_tid'])
    if k not in old:continue
    dd=delta(old[k],c,['steps'])['steps'];total+=dd;rates.append(dict(slot=c['index'],tid=c['native_tid'],steps_per_s=dd/span))
   dm=delta(a['main'],b['main'],['steps'])['steps'];r.update(step_span_s=span,main_steps_per_s=dm/span,stable_identity_guest_steps_per_s=(total+dm)/span,child_step_rates=rates)
  out.append(r)
 pairs=[];i=0
 while i+1<len(out):
  a,b=out[i:i+2]
  if b['segment']==a['segment']+1 and a['phase']==b['phase']and a['policy']!=b['policy']:
   modes={a['policy']:a,b['policy']:b};f,m=modes['fifo'],modes['main-v1'];pairs.append(dict(segments=[a['segment'],b['segment']],phase=a['phase'],fifo_Presents_per_s=f['Presents_per_s'],main_Presents_per_s=m['Presents_per_s'],Present_ratio=m['Presents_per_s']/f['Presents_per_s']if f['Presents_per_s']else None));i+=2
  else:i+=1
 return dict(status='diagnostic_phase_observation_not_causal_oracle',windows=out,pairs=pairs,rejected=rejected,complete_profile_batches=len(groups),raw_policy_windows=len(windows),source_sha256={n:file_sha(p/n)for n in ['observations.jsonl','steps.jsonl','native-counts.jsonl']if(p/n).exists()},limits=['Native Present wrapper calls, not display refresh or unique images.','Observer menu show/hide calls are broad phase markers, not visual scene proof.','Independent counter spans and completed-held/queued accounting are asynchronous; long waits can cross interval edges.','Wake timing covers return-to-admission for three known native synchronization adapters, excludes wake-before-return and other provider waits.','Main denotes embedding-registered main turn; no separate frame-thread identity is inferred.','Other original HOST run and native desktop activity share this machine; policy windows are sequential and work/scene state changes.','Profiling adds timing and queue-lock overhead on both arms.','No coherent concurrent CPU oracle or Android/gameplay speedup is established.'])
if __name__=='__main__':
 p=Path(sys.argv[1]);r=summarize(p);Path(sys.argv[2]).write_text(json.dumps(r,indent=2)+'\n');print(json.dumps(dict(windows=len(r['windows']),pairs=r['pairs'],rejected=r['rejected'])))
