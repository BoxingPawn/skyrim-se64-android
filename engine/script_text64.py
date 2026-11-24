#!/usr/bin/env python3
"""US printable text -> ordinary SDL key transitions; no guest memory writes.

The original keyboard loop converts buffered DIK events through ToUnicode.
All transitions, including Shift, use the same DirectInput path as real keys.
"""
import argparse
import json
import struct

MAGIC = 0x34364B53  # SK64, separate companion channel; XInput v2 is unchanged.
VERSION = 1
MAX_EVENTS = 128


def key_events(text):
    if type(text) is not str or not 1 <= len(text) <= 32:
        raise ValueError('Text must contain 1..32 printable US ASCII characters')
    plain = "1234567890-=[]\\;'`,./"
    shifted = '!@#$%^&*()_+{}|:"~<>?'
    scans = (30,31,32,33,34,35,36,37,38,39,45,46,47,48,49,51,52,53,54,55,56)
    out = []
    for ch in text:
        shift = False
        if 'a' <= ch <= 'z' or 'A' <= ch <= 'Z':
            scan = 4 + ord(ch.lower()) - ord('a')
            shift = ch.isupper()
        elif ch == ' ':
            scan = 44
        elif ch in plain:
            scan = scans[plain.index(ch)]
        elif ch in shifted:
            scan = scans[shifted.index(ch)]
            shift = True
        else:
            raise ValueError('Only printable US ASCII is supported; no Enter, IME, or Unicode fallback')
        if shift: out.append((225,1))
        out.extend(((scan,1),(scan,0)))
        if shift: out.append((225,0))
    return out


def keyboard_request(events, nonce, pid, interval_ms=50):
    if (type(nonce) is not int or not 0 < nonce < 1 << 64 or
        type(pid) is not int or not 0 < pid < 1 << 31 or
        type(interval_ms) is not int or not 50 <= interval_ms <= 2000 or
        not 1 <= len(events) <= MAX_EVENTS):
        raise ValueError('Invalid keyboard request header')
    held = set()
    for scan,down in events:
        if type(scan) is not int or not 1 <= scan < 512 or type(down) is not int or down not in (0,1):
            raise ValueError('Invalid SDL key transition')
        if (scan in held) == bool(down): raise ValueError('Unbalanced key transitions')
        if down: held.add(scan)
        else: held.remove(scan)
    if held: raise ValueError('Request must release all keys')
    return struct.pack('<IIQIIII',MAGIC,VERSION,nonce,pid,len(events),interval_ms,0) + b''.join(struct.pack('<HBB',s,d,0) for s,d in events)


def event_script(text, menu='RaceSexMenu', delay=180, spacing=4, occurrence=1):
    if menu not in ('MainMenu','LoadingMenu','MessageBoxMenu','RaceSexMenu'):
        raise ValueError('Unknown observed menu')
    if any(type(n) is not int or n < 1 for n in (spacing,occurrence)) or type(delay) is not int or delay < 0:
        raise ValueError('Invalid script timing')
    return ','.join(f'menu_show:{menu}#{occurrence}+{delay+i*spacing}:SDL_{s}:{d}' for i,(s,d) in enumerate(key_events(text)))



def present_script(text, present, spacing=4):
    if type(present) is not int or present < 1 or type(spacing) is not int or spacing < 1:
        raise ValueError('Present and spacing must be positive integers')
    return ','.join(f'{present+i*spacing}:{scan}:{down}' for i,(scan,down) in enumerate(key_events(text)))


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--text',required=True)
    p.add_argument('--menu',default='RaceSexMenu')
    p.add_argument('--delay',type=int,default=180)
    p.add_argument('--spacing',type=int,default=4)
    p.add_argument('--occurrence',type=int,default=1)
    p.add_argument('--events-json',action='store_true')
    p.add_argument('--present',type=int,help='Emit legacy SE64_SCRIPT_KEYS at an observed successful Present count')
    a=p.parse_args()
    try:
        print(json.dumps(key_events(a.text)) if a.events_json else present_script(a.text,a.present,a.spacing) if a.present is not None else event_script(a.text,a.menu,a.delay,a.spacing,a.occurrence))
    except ValueError as e: p.error(str(e))

if __name__=='__main__': main()
