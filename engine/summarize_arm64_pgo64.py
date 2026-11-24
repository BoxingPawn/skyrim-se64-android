#!/usr/bin/env python3
"""Aggregate bounded HOST batches and an explicitly conditional CPU model.

The original scene inputs and ARM timings are unavailable. Never assign shared
helper PCs to a caller, nor translate this CPU model into wall-time/FPS claims.
"""
import argparse
from collections import Counter
import json
import math
from pathlib import Path
import statistics


def phase_projection(speeds, report):
    weights=Counter()
    for row in report['rows']:
        if row['dso']=='libse64bodybundle.so' and row['symbol'].startswith('se_f_'):
            target='0x'+row['symbol'][5:]
            if target in speeds:
                weights[target]+=(row['period']/report['raw_period_sum']
                                  if 'period' in row else row['percent']/100)
    reduction=sum(weight*(1-1/speeds[t]) for t,weight in weights.items())
    return dict(selected_direct_cpu_percent=100*sum(weights.values()),
                conditional_cpu_reduction_percent=100*reduction,
                conditional_cpu_speedup=1/(1-reduction))


def summarize(benchmarks, profile, reports, no_compile_overlap=False):
    targets=set(profile['targets'])
    if not targets or len(targets)!=len(profile['targets']) or not benchmarks:
        raise ValueError('unique nonempty target list and benchmarks required')
    rows=[]
    repetitions=benchmarks[0]['repetitions']
    for run,value in enumerate(benchmarks):
        if not value['pass'] or value['repetitions']!=repetitions or value['rounds']!=7:
            raise ValueError('failed/mixed benchmark profile')
        seen=set()
        for row in value['rows']:
            key=(row['target'],row['shape'],row['round'])
            if (key in seen or row['target'] not in targets or row['shape'] not in range(4)
                    or row['round'] not in range(7) or not row['state_memory_equal']
                    or len(row['cpu_ns'])!=2 or min(row['cpu_ns'])<=0):
                raise ValueError('duplicate/incomplete/failed batch')
            seen.add(key);rows.append(dict(row,run=run+1))
        if len(seen)!=len(targets)*4*7:
            raise ValueError('missing target/shape/round')
    details=[];speeds={}
    for target in profile['targets']:
        shapes=[]
        for shape in range(4):
            values=[r for r in rows if r['target']==target and r['shape']==shape and r['round']>0]
            if len({(r['steps'],r['status']) for r in values})!=1:
                raise ValueError('different guest workload between rounds/runs')
            baseline=statistics.median(r['cpu_ns'][0] for r in values)
            candidate=statistics.median(r['cpu_ns'][1] for r in values)
            shapes.append(dict(shape=shape,baseline_median_ns=baseline,
                               candidate_median_ns=candidate,speedup=baseline/candidate,
                               steps_per_call=values[0]['steps']/repetitions,status=values[0]['status']))
        speed=math.exp(statistics.mean(math.log(r['speedup']) for r in shapes))
        speeds[target]=speed;details.append(dict(target=target,speedup=speed,shapes=shapes))
    return dict(passed=True,runs=len(benchmarks),bodies=len(targets),batches=len(rows),
                warmup_batches_excluded=len(targets)*4*len(benchmarks),
                measured_batch_pairs=sum(r['round']>0 for r in rows),
                body_invocations=len(rows)*2*repetitions,
                per_body_geomean_speedup_median=statistics.median(speeds.values()),
                per_body_speedup_min=min(speeds.values()),per_body_speedup_max=max(speeds.values()),
                projection=[dict(phase=phase,**phase_projection(speeds,report)) for phase,report in reports],
                affinity=[v['affinity_cpu'] for v in benchmarks],
                load_before=[v['load_before'] for v in benchmarks],
                status_batch_pairs=dict(Counter(str(r['status']) for r in rows)),
                all_final_cpu_memory_equal=True,
                no_own_compiler_or_signer_overlap=no_compile_overlap,
                clock_profile='identical deterministic MONOTONIC inputs inside bodies; real THREAD_CPUTIME timing',
                measurement='median six timed rounds per shape/run; equal four-shape geometric mean per body; CPU resets included',
                scope='HOST x86 authored bounded root-entry inputs, including explicit stops; not captured scene states. '
                      'Apply HOST speedups only to direct body self share. Helpers/linker/GPU/blocked wall time unassigned. '
                      'Projection assumes these inputs and ARM respond like HOST; not Android speed/FPS proof.',
                per_body=details)


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--benchmark',action='append',required=True)
    p.add_argument('--profile',required=True)
    p.add_argument('--phase-report',action='append',required=True,help='PHASE=private report')
    p.add_argument('--no-own-compile-overlap',action='store_true',help='declare the run receipt verified no owned compiler/signer overlap')
    p.add_argument('--output',required=True)
    a=p.parse_args()
    reports=[]
    for item in a.phase_report:
        phase,path=item.split('=',1);reports.append((phase,json.loads(Path(path).read_text())))
    result=summarize([json.loads(Path(f).read_text()) for f in a.benchmark],
                     json.loads(Path(a.profile).read_text()),reports,a.no_own_compile_overlap)
    Path(a.output).write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({k:v for k,v in result.items() if k!='per_body'}))


if __name__=='__main__':main()
