#!/usr/bin/env python3
"""Derive a disjoint block-play / block-locals root pair with PLAY PRIORITY.

Why: the block-play body is the cheaper per-instruction shape. For the same root the play body
stores RIP only where it is observable, has no per-instruction
se_cached_tls_se_instruction_observe64 and no se_step, and (with --epoch-hoist) loads the memory
epoch ticket once per block instead of once per access. The locals body keeps all three
per-instruction costs. Measured on the input70 (play) vs input71 (locals) bundles for the same
1,291 roots: +47 % code bytes and +40..75 % helper calls per guest instruction for the locals
shape (see .work/agents/se64-ds-mainpath/RESULT.md).

Usage:
  hotroots_play_priority64.py --play p.json [--span s.json] [--locals l.json] \
      --out-play play.json --out-locals locals.json [--report report.json]

The emitted play profile is the union of every profile that asked for the play shape; the emitted
locals profile is the requested locals roots minus that union (the roots body_bundle64.py would
otherwise drop from the bundle). Both files are format-1 profiles in the order the generator
reads them (ascending target), and the pair is proven disjoint before it is written.
"""
import argparse
import json
import sys
from pathlib import Path


def read(path):
    value = json.loads(Path(path).read_text())
    if value.get('format') != 1 or not isinstance(value.get('targets'), list):
        raise ValueError('%s: layout profile format/targets' % path)
    out = []
    for raw in value['targets']:
        if not isinstance(raw, str) or not raw.startswith('0x') or not raw[2:] or any(
                ch not in '0123456789abcdef' for ch in raw[2:]):
            raise ValueError('%s: target must be a full-width hexadecimal string' % path)
        out.append(int(raw, 16))
    if len(set(out)) != len(out):
        raise ValueError('%s: duplicate target' % path)
    return out


def write(path, roots, source):
    data = {'format': 1, 'source': source, 'targets': ['0x%x' % t for t in roots]}
    Path(path).write_text(json.dumps(data, indent=1) + '\n')


def derive(play, locals_roots):
    play = sorted(set(play))
    return play, sorted(set(locals_roots) - set(play))


def main(argv=None):
    p = argparse.ArgumentParser()
    p.add_argument('--play', action='append', default=[], help='profile that must keep the play shape (repeatable)')
    p.add_argument('--locals', action='append', default=[], help='requested locals profile (repeatable)')
    p.add_argument('--out-play', required=True)
    p.add_argument('--out-locals', required=True)
    p.add_argument('--report')
    a = p.parse_args(argv)
    play, locals_roots = [], []
    for path in a.play: play += read(path)
    for path in a.locals: locals_roots += read(path)
    play, locals_roots = derive(play, locals_roots)
    if set(play) & set(locals_roots):
        raise SystemExit('internal: play/locals overlap after derivation')
    write(a.out_play, play, 'play priority: union of %s' % (', '.join(a.play) or 'nothing'))
    write(a.out_locals, locals_roots, 'play priority: %s minus the play roots' % (', '.join(a.locals) or 'nothing'))
    report = {'play_targets': len(play), 'locals_targets': len(locals_roots),
              'removed_from_locals': len(set(x for path in a.locals for x in read(path))) - len(locals_roots),
              'disjoint': not (set(play) & set(locals_roots))}
    if a.report: Path(a.report).write_text(json.dumps(report, indent=1) + '\n')
    print(json.dumps(report))
    return 0


if __name__ == '__main__':
    sys.exit(main())
