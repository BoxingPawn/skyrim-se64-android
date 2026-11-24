#!/usr/bin/env python3
"""Length-preserving [Papyrus] overlay for the original default INI fixture.

The original game copies Skyrim_default.ini to Documents\\Skyrim.INI during its
own startup and parses that copy (INISettingCollection).  The generated driver
stages that copy from ./source-file.bin and pins its exact size
(SOURCE_FILE_BYTES), so an overlay MUST keep the byte length.  No game bytes are
stored here: the tool edits the user's private file and writes a private output.

Only the three compiled-default-zero diagnostic keys may be dropped to make room
(bEnableLogging/bEnableTrace/bLoadDebugInformation: static default 0 in
SkyrimSE.exe 0x1419... setting table, value precedes name pointer); every other
line stays byte-identical.  The output is a DISTINCT startup profile: the INI
bytes are embedded in the serialized startup prefix, so the default strict-prefix
SHA is not claimed for it.

Original defaults (static, SkyrimSE.exe setting objects, value at name-ptr - 8):
  fUpdateBudgetMS=1.2  fExtraTaskletBudgetMS=1.2  fPostLoadUpdateTimeMS=2000.0
  iMinMemoryPageSize=128 iMaxMemoryPageSize=512 iMaxAllocatedMemoryBytes=153600
  bEnableLogging/bEnableTrace/bLoadDebugInformation/bEnableProfiling=0
"""
import argparse, hashlib, json, re, sys
from pathlib import Path

ALLOWED = {'fupdatebudgetms', 'fextrataskletbudgetms', 'fpostloadupdatetimems'}
DROPPABLE_DEFAULT_ZERO = {'benablelogging', 'benabletrace', 'bloaddebuginformation'}
VALUE = re.compile(r'^[0-9]{1,6}(\.[0-9]{1,3})?$')


def overlay(data, values):
    """data: bytes of the original INI (CRLF); values: {key: str}. Returns bytes of equal length."""
    for k, v in values.items():
        if k.lower() not in ALLOWED:
            raise ValueError('key outside the Papyrus budget profile: ' + k)
        if not VALUE.match(v) or float(v) <= 0 or float(v) > 100000:
            raise ValueError('bad value for %s: %r' % (k, v))
    if b'\0' in data or b'\r\n' not in data or data.count(b'\n') != data.count(b'\r\n'):
        raise ValueError('expected NUL-free CRLF INI')
    text = data.decode('latin1')
    m = list(re.finditer(r'(?im)^\[papyrus\]\r\n', text))
    if len(m) != 1:
        raise ValueError('exactly one [Papyrus] section required')
    start = m[0].end()
    nxt = re.search(r'(?m)^\[', text[start:])
    end = start + nxt.start() if nxt else len(text)
    lines = text[start:end].split('\r\n')
    if lines and lines[-1] == '':
        lines.pop()
    body = []
    pending = dict(values)
    for line in lines:
        if not line.strip():
            body.append(line); continue
        key = line.split('=', 1)[0].strip().lower()
        if key in {k.lower() for k in pending}:
            orig = next(k for k in pending if k.lower() == key)
            body.append('%s=%s' % (line.split('=', 1)[0], pending.pop(orig)))
        else:
            body.append(line)
    for k, v in pending.items():
        body.append('%s=%s' % (k, v))
    section_len = end - start
    def size(b): return sum(len(x) + 2 for x in b)
    # make room by dropping compiled-default-zero keys whose value is exactly 0
    if size(body) > section_len:
        for line in list(body):
            if size(body) <= section_len: break
            key, _, val = line.partition('=')
            if key.strip().lower() in DROPPABLE_DEFAULT_ZERO and val.strip() == '0':
                body.remove(line)
    pad = section_len - size(body)
    if pad < 0 or pad % 2:
        raise ValueError('cannot preserve length (pad=%d)' % pad)
    body += [''] * (pad // 2)
    out = (text[:start] + '\r\n'.join(body) + ('\r\n' if body else '') + text[end:]).encode('latin1')
    if len(out) != len(data):
        raise ValueError('internal length mismatch')
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--source', required=True, type=Path, help='private original Skyrim_Default.ini / source-file.bin')
    p.add_argument('--output', required=True, type=Path)
    p.add_argument('--update-ms', default='50'); p.add_argument('--tasklet-ms', default='50')
    p.add_argument('--post-load-ms', default='2000')
    a = p.parse_args()
    data = a.source.read_bytes()
    out = overlay(data, {'fUpdateBudgetMS': a.update_ms, 'fExtraTaskletBudgetMS': a.tasklet_ms,
                         'fPostLoadUpdateTimeMS': a.post_load_ms})
    with a.output.open('xb') as f:
        f.write(out)
    print(json.dumps({'source_sha256': hashlib.sha256(data).hexdigest(), 'output_sha256': hashlib.sha256(out).hexdigest(),
                      'bytes': len(out), 'scope': 'distinct startup profile; default strict-prefix SHA not claimed'}))


if __name__ == '__main__':
    main()
