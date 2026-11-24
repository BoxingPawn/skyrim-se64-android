"""Conservative progress windows from existing original-run observations.

No image, capture payload, or guest memory is read. Bridge wall_ms is elapsed
from its first native call, not native-process launch. Events are bracketed by
adjacent bridge reports. A read is counted only at its capture record; rates
start at a complete timing report strictly after queued Yes, never interpolate
across NEW's long frame stall. This does not verify I/O or concurrent CPU state.
"""
import argparse
import json
from pathlib import Path
import re

TIMING = re.compile(r'^d3d11_timing presents=(\d+) wall_ms=(\d+) d3d11_ms=(\d+) present_ms=(\d+)$')
KEY = re.compile(r'^script_event_input present=(\d+) kind=SDL code=40 down=1 queued=1$')


def interval(a, b):
    ms = b['wall_ms']-a['wall_ms']
    if ms <= 0:return None
    return {'seconds': ms/1000, 'reads': b['reads']-a['reads'],
            'read_bytes': b['read_bytes']-a['read_bytes'],
            'reads_per_minute': (b['reads']-a['reads'])*60000/ms,
            'presents_per_minute': (b['presents']-a['presents'])*60000/ms,
            'bridge_call_seconds': (b['d3d11_ms']-a['d3d11_ms'])/1000,
            'present_wrapper_seconds': (b['present_ms']-a['present_ms'])/1000}


def analyze_lines(lines):
    points, events, presses = [], [], []
    reads = total = seeks = malformed = 0
    menu_seen = False
    for number, raw in enumerate(lines):
        line = raw.rstrip('\n')
        if 'capture=native-read-' in line:
            reads += 1
            m = re.search(r' bytes=(\d+)', line)
            if m:total += int(m[1])
            else:malformed += 1
        if line.startswith('original_file_seek '):seeks += 1
        m = TIMING.match(line)
        if m:
            point = dict(zip(('presents','wall_ms','d3d11_ms','present_ms'),map(int,m.groups())))
            points.append(dict(point, line=number, reads=reads, read_bytes=total, seeks=seeks))
        if line.startswith('script_event_observed ') and 'event=menu_show menu=MainMenu ' in line:menu_seen = True
        m = KEY.match(line)
        if menu_seen and m and int(m[1]) not in presses:
            presses.append(int(m[1]))
            if len(presses)==2:events.append({'name':'queued_yes','line':number,'event':line})
        if line.startswith('script_event_observed '):
            for name, key in [('main_menu','event=menu_show menu=MainMenu '),
                              ('level_loading','event=menu_show menu=LoadingMenu occurrence=2 '),
                              ('loading_hidden','event=menu_hide menu=LoadingMenu occurrence=2 ')]:
                if key in line:events.append({'name':name,'line':number,'event':line})
    for e in events:
        before = [p for p in points if p['line'] < e['line']]
        after = [p for p in points if p['line'] > e['line']]
        e['bridge_seconds_bracket'] = [before[-1]['wall_ms']/1000 if before else None,
                                       after[0]['wall_ms']/1000 if after else None]
    def phase_window(name):
        event = next((e for e in events if e['name']==name), None)
        start = next((p for p in points if event and p['line']>event['line']),None)
        first = whole = None
        if start:
            selected = [p for p in points if p['line']>start['line'] and p['wall_ms']<=start['wall_ms']+600000]
            if selected:first = interval(start,selected[-1])
            if points[-1]['line']>start['line']:whole = interval(start,points[-1])
        return start, first, whole
    start, first, whole = phase_window('queued_yes')
    level_start, level_first, level_whole = phase_window('level_loading')
    return {'events':events,'timings':points,'reads':reads,'read_bytes':total,'seeks':seeks,
            'malformed_read_lines':malformed,'post_yes_first_report':start,
            'first_post_yes_window_up_to_600s':first,'whole_post_yes_timed_window':whole,
            'level_loading_first_report':level_start,
            'first_level_loading_window_up_to_600s':level_first,
            'whole_level_loading_timed_window':level_whole,
            'limitations':['bridge time origin differs from process start',
                          'capture records counted; payloads need independent verifier',
                          'Present wrapper time includes turn reacquisition and can overlap loader work',
                          'longer intervals may contain different work; no causal speedup from unmatched windows']}


if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__);ap.add_argument('log',type=Path);ap.add_argument('--output',type=Path)
    ns=ap.parse_args()
    with ns.log.open(errors='replace') as f:result=analyze_lines(f)
    text=json.dumps(result,indent=2)+'\n'
    if ns.output:ns.output.write_text(text)
    else:print(text,end='')
