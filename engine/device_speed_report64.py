#!/usr/bin/env python3
"""Offline device timing/accounting; never accesses a device or game payload.
Monitor rows are cumulative observations, so checkpoint times are brackets.
D3D timing sums overlap other guest threads and include scheduling/lock waits.
They must not be interpreted as exclusive CPU attribution or added to wall time.
"""
import argparse,collections,json,pathlib,re
TIMING=re.compile(r'd3d11_timing presents=(\d+) wall_ms=(\d+) d3d11_ms=(\d+) present_ms=(\d+)')
READ=re.compile(r'original_file_result operation=2 result=0x1 LastError=\d+ status=0 bytes=(\d+)\b')
AUDIO=re.compile(r'^original_XAudio27_call .*?target=(0x[0-9a-f]+).*?status=(-?\d+)\b')

def monitor_summary(rows):
    if not rows:raise ValueError('empty monitor')
    prev=None
    for row in rows:
        for key in ('time','elapsed_seconds','reads','read_bytes'):
            if key not in row:raise ValueError('missing monitor '+key)
        if prev and any(row[k]<prev[k] for k in ('time','elapsed_seconds','reads','read_bytes')):raise ValueError('nonmonotonic monitor counters')
        prev=row
    checkpoints=[]
    for threshold in (13000,15000,18000,18700,20000,21300,22000,23000,24000,24800):
        previous=None
        for row in rows:
            if row['reads']>=threshold:
                checkpoints.append({'reads':threshold,'seconds_lower':previous['elapsed_seconds'] if previous else 0,'seconds_upper':row['elapsed_seconds']});break
            previous=row
        else:checkpoints.append({'reads':threshold,'censored_after_seconds':rows[-1]['elapsed_seconds']})
    intervals=[]
    for a,b in zip(rows,rows[1:]):
        seconds=b['time']-a['time']
        if seconds<=0:continue
        item={'from_seconds':a['elapsed_seconds'],'to_seconds':b['elapsed_seconds'],'reads_per_minute':(b['reads']-a['reads'])*60/seconds,'bytes_per_second':(b['read_bytes']-a['read_bytes'])/seconds,'reads_delta':b['reads']-a['reads']}
        if 'process_cpu_ticks' in a and 'process_cpu_ticks' in b:
            item['process_cpu_ticks_per_wall_second']=(b['process_cpu_ticks']-a['process_cpu_ticks'])/seconds
        intervals.append(item)
    return {'checkpoints':checkpoints,'intervals':intervals,'last_elapsed_seconds':rows[-1]['elapsed_seconds'],'last_reads':rows[-1]['reads'],'last_read_bytes':rows[-1]['read_bytes']}

def log_summary(lines):
    timing=[];audio=collections.Counter();reads=read_bytes=0;line_count=0
    for line in lines:
        line_count+=1
        m=TIMING.search(line)
        if m:
            v=dict(zip(('presents','wall_ms','d3d11_ms','present_ms'),map(int,m.groups())))
            if v['present_ms']>v['d3d11_ms']:raise ValueError('Present time exceeds its enclosing D3D total')
            if timing and any(v[k]<timing[-1][k] for k in v):raise ValueError('nonmonotonic D3D counters')
            timing.append(dict(v,reads_at_line=reads,read_bytes_at_line=read_bytes))
        m=READ.search(line)
        if m:reads+=1;read_bytes+=int(m[1])
        m=AUDIO.search(line)
        if m:audio[(m[1],int(m[2]))]+=1
    result={'logged_reads':reads,'logged_read_bytes':read_bytes,'lines':line_count,'audio_calls':[{'target':t,'status':s,'calls':n} for (t,s),n in audio.most_common()],'timing':timing,'I_O_claim':'logged results only, no payload-source equality'}
    if timing:
        last=timing[-1];result['final_timing_ratios']={'d3d11_wall_ratio':last['d3d11_ms']/last['wall_ms'] if last['wall_ms'] else None,'present_wall_ratio':last['present_ms']/last['wall_ms'] if last['wall_ms'] else None,'nonpresent_d3d11_ms':last['d3d11_ms']-last['present_ms']}
    return result

def report(rows,driver=None,menu=None,yes=None):
    result={'monitor':monitor_summary(rows),'limits':['Checkpoint lower bound is preceding cumulative observation, not interpolated completion.','D3D timing includes lock/scheduling/reacquire waits and overlaps other guest threads.','CPU ticks require independently known USER_HZ before conversion to core utilization.','Older user-only CPU profile does not attribute blocked wall time or current post-NEW audio work.']}
    for name,epoch in [('viewed_menu',menu),('yes_request',yes)]:
        if epoch is None:continue
        before=[r for r in rows if r['time']<=epoch];after=[r for r in rows if r['time']>=epoch]
        result[name]={'epoch':epoch,'elapsed_seconds':epoch-(rows[0]['time']-rows[0]['elapsed_seconds']),'reads_lower':before[-1]['reads'] if before else 0,'reads_upper':after[0]['reads'] if after else None}
        if name=='yes_request' and before:
            a=before[-1];b=rows[-1];end=b['time'];end_source='last monitor observation'
            for row in rows:
                match=re.search(r'\btime=(\d+)\s+kind=exit\b',row.get('driver_exit',''))
                if match and a['time']<=int(match[1])<=b['time']:
                    end=float(match[1]);end_source='native exit receipt, one-second resolution';break
            seconds=end-a['time'];result['post_yes_observed_window']={'from_epoch':a['time'],'to_epoch':end,'end_source':end_source,'seconds':seconds,'reads_delta':b['reads']-a['reads'],'bytes_delta':b['read_bytes']-a['read_bytes'],'reads_per_minute':(b['reads']-a['reads'])*60/seconds if seconds else None}
    if driver is not None:result['driver']=log_summary(driver)
    return result

def main():
    p=argparse.ArgumentParser();p.add_argument('--monitor',type=pathlib.Path,required=True);p.add_argument('--driver-log',type=pathlib.Path);p.add_argument('--menu-epoch',type=float);p.add_argument('--yes-epoch',type=float);p.add_argument('--out',type=pathlib.Path,required=True);a=p.parse_args()
    rows=[json.loads(s) for s in a.monitor.read_text().splitlines() if s.strip()]
    if a.driver_log:
        with a.driver_log.open(errors='replace') as f:r=report(rows,f,a.menu_epoch,a.yes_epoch)
    else:r=report(rows,None,a.menu_epoch,a.yes_epoch)
    a.out.write_text(json.dumps(r,indent=2)+'\n');print(json.dumps({'rows':len(rows),'last_reads':r['monitor']['last_reads'],'out':str(a.out)}))
if __name__=='__main__':main()
