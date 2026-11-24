#!/usr/bin/env python3
"""Offline fixed-checkpoint device comparison; no device or payload access."""
import argparse,json,pathlib

def checkpoint(rows,reads):
    previous=0.0
    for row in rows:
        current=row['native_elapsed_seconds']
        if row['reads']>=reads:
            return {'lower_seconds':previous,'upper_seconds':row.get('native_elapsed_seconds_upper',current)}
        previous=current
    return {'censored_after_seconds':previous}

def summarize(rows,full_read_counts=True,start=13000,end=18700):
    if not rows:raise ValueError('empty monitor')
    previous=None;pid=None;hz=None
    for row in rows:
        if 'native_elapsed_seconds' not in row or row['native_elapsed_seconds']<0:
            raise ValueError('native process clock required')
        if row.get('driver_pid') is None:raise ValueError('live driver PID required')
        if pid is None:pid=row['driver_pid'];hz=row['USER_HZ']
        if row['driver_pid']!=pid or row['USER_HZ']!=hz or hz<=0:
            raise ValueError('PID/clock changed')
        if previous and any(row[k]<previous[k] for k in ('native_elapsed_seconds','reads','read_bytes')):
            raise ValueError('monitor reset/reordering')
        previous=row
    result={'samples':len(rows),'native_seconds':rows[-1]['native_elapsed_seconds'],
            'first_native_observation_seconds':rows[0]['native_elapsed_seconds'],
            'USER_HZ':hz,'driver_pid':pid,'full_read_counts':full_read_counts,
            'sampled_peak_kB':{},'checkpoint_window':None,'guest_instructions_per_second':None,
            'limits':['PSS/swap peaks are sampled; missing counters are unknown.',
                      'No all-thread guest instruction counter is available in this profile.',
                      'Fixed startup checkpoints do not establish menu or completed load time.']}
    for key in ('VmRSS','VmHWM','Pss','SwapPss'):
        values=[r['memory_fields_kB'][key] for r in rows if key in r.get('memory_fields_kB',{})]
        result['sampled_peak_kB'][key]=max(values) if values else None
    if full_read_counts:
        a=checkpoint(rows,start);b=checkpoint(rows,end)
        window={'start_reads':start,'end_reads':end,'start':a,'end':b}
        if 'lower_seconds' in a and 'lower_seconds' in b:
            lower=max(0,b['lower_seconds']-a['upper_seconds'])
            upper=b['upper_seconds']-a['lower_seconds']
            window['duration_seconds']={'lower':lower,'upper':upper}
            window['reads_per_minute']={'lower':(end-start)*60/upper if upper else None,
                                        'upper':(end-start)*60/lower if lower else None}
        result['checkpoint_window']=window
    else:result['limits'].append('Fast route bypasses payload-capture counters; checkpoint/read-rate metrics unavailable.')
    a,b=rows[0],rows[-1];seconds=b['native_elapsed_seconds']-a['native_elapsed_seconds']
    for key in ('minor_faults','major_faults','process_cpu_ticks'):
        if key in a and key in b:
            result[key+'_delta']=b[key]-a[key]
    if seconds>0 and 'process_cpu_ticks_delta' in result:
        result['average_native_process_CPU_cores']=result['process_cpu_ticks_delta']/hz/seconds
    if b['native_elapsed_seconds']>0 and 'process_cpu_ticks' in b:
        result['cumulative_native_process_CPU_cores']=b['process_cpu_ticks']/hz/b['native_elapsed_seconds']
    return result

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('runs',type=pathlib.Path,help='JSON list with id, monitor, full_read_counts, optional evidence')
    p.add_argument('--out',type=pathlib.Path,required=True)
    a=p.parse_args();result=[]
    for run in json.loads(a.runs.read_text()):
        rows=[json.loads(s) for s in pathlib.Path(run['monitor']).read_text().splitlines() if s.strip()]
        rows=[r for r in rows if r.get('driver_pid') is not None]
        result.append({'id':run['id'],'evidence':run.get('evidence',{}),
                       'measurement':summarize(rows,run['full_read_counts'])})
    a.out.write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({'runs':len(result),'out':str(a.out)}))
if __name__=='__main__':main()
