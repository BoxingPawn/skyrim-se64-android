import subprocess, sys, json, base64, re
src = open('/tmp/w/asm/forms.s').read().splitlines()
recs = json.load(open('/tmp/w/forms_map.json'))
marker = bytes.fromhex('0f1f840000000000')
# iterate: assemble; on failure, drop the offending form and record why
forms = {r['i']: r for r in recs}
lines = list(src)
pending = [r['i'] for r in recs if r['class'] in ('reg', 'mem')]
dropped = {}
while True:
    open('/tmp/f.s', 'w').write('\n'.join(lines) + '\n')
    p = subprocess.run(['as', '-o', '/tmp/f.o', '/tmp/f.s'], capture_output=True, text=True)
    if p.returncode == 0:
        break
    m = re.search(r'/tmp/f.s:(\d+): (Error:.*)', p.stderr)
    if not m:
        print(json.dumps({'fatal': p.stderr[:500]})); sys.exit(1)
    ln = int(m.group(1)) - 1
    while not lines[ln].lstrip().startswith('.Lform'):
        ln -= 1
    idx = int(lines[ln].strip()[len('.Lform'):].rstrip(':'))
    dropped[idx] = m.group(2)[:120]
    # remove 3 lines: label at ln, insn ln+1, marker ln+2
    del lines[ln:ln + 3]
    pending.remove(idx)
subprocess.run(['objcopy', '-O', 'binary', '--only-section=.text', '/tmp/f.o', '/tmp/f.bin'], check=True)
blob = open('/tmp/f.bin', 'rb').read()
segs = blob.split(marker)
out = []
for s in segs:
    if not s:
        continue
    out.append(s.hex())
print(json.dumps({'enc': out, 'dropped': dropped, 'nseg': len(out), 'extra': len(blob.split(marker)) - 1 - len(out)}))
