#!/usr/bin/env python3
"""NOSTEP: lift the accepted hot-root set (CODEGEN8/10: 1,291 roots) with legacy / play / locals, report
canonical-digest equality, static block statistics weighted by sampled native weight, and write the C
for native compile + size comparison. Private C goes OUTSIDE the checkout (--output)."""
import argparse, hashlib, json, re, sys, time
from pathlib import Path
ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))
from pe64 import Image
from body_bundle64 import lift_target, chain_limit_for
from lift import EXTENSION_HEADERS

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--image', type=Path, required=True); ap.add_argument('--roots', type=Path, required=True)
    ap.add_argument('--output', type=Path, required=True); ap.add_argument('--limit', type=int, default=0)
    ap.add_argument('--min', type=int, default=1)
    a = ap.parse_args()
    out = a.output.resolve()
    assert ROOT not in out.parents and out != ROOT
    im = Image(str(a.image)); assert im.sha256 == '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
    ends = {lo: hi for lo, hi, _ in im.unwind_ranges()}; starts = sorted(ends)
    chain = chain_limit_for(im, (ends, starts))
    prep = json.loads(a.roots.read_text())
    recs = prep['accepted'][:a.limit] if a.limit else prep['accepted']
    runtime_sha = hashlib.sha256((ROOT/'runtime.h').read_bytes()).hexdigest()
    for mode in ('legacy', 'play', 'locals'):
        (out/mode).mkdir(parents=True, exist_ok=True)
    st = dict(roots=0, digest_equal=0, digest_differ=0, failed=0, locals_failed=0, weight=0.0)
    agg = dict(instr=0, fast_instr=0, blocks=0, fast_blocks=0, wsum=0.0, w_fast_instr=0.0, w_instr=0.0)
    t0 = time.monotonic(); excluded = []
    from collections import Counter
    mn = Counter(); sizes = Counter()
    for i, rec in enumerate(recs):
        target = int(rec['target'], 16); w = rec.get('native_weight', 1)
        try:
            f = lift_target(im, target, None, (ends, starts), chain)
            canonical = f.emit(multi_entry=True)
        except Exception as e:
            st['failed'] += 1; excluded.append((rec['target'], 'lift ' + str(e)[:80])); continue
        digest = hashlib.sha256(canonical.encode()).hexdigest()
        if digest != rec['source_sha256']:
            st['digest_differ'] += 1
        else:
            st['digest_equal'] += 1
        try:
            bodies = {'legacy': canonical, 'play': f.emit(multi_entry=True, block_play=a.min), 'locals': f.emit(multi_entry=True, block_locals=a.min)}
        except Exception as e:
            st['locals_failed'] += 1; excluded.append((rec['target'], 'emit ' + str(e)[:80])); continue
        st['roots'] += 1; st['weight'] += w
        # static statistics of the locals layout: fast blocks / instructions inside them
        loc = bodies['locals']
        ls = f.locals_stats
        total = ls['instructions']; fast_instr = ls['local'] + ls['branch']
        agg['instr'] += total; agg['fast_instr'] += fast_instr; agg['fast_blocks'] += ls['fast_blocks']; agg['blocks'] += ls['blocks']
        agg['w_instr'] += w * total; agg['w_fast_instr'] += w * fast_instr
        mn.update({k: v for k, v in ls['legacy_final_mnemonics'].items()}); sizes.update(ls['fast_block_sizes'])
        for mode, body in bodies.items():
            extras = [h for h, markers in sorted(EXTENSION_HEADERS.items()) if any(m in body for m in markers)]
            name = 'body_%016x' % target
            text = '#include "body_abi64.h"\n' + ''.join('#include "%s"\n' % h for h in extras) + '\n' + body + '\n'
            text += f'int se_body_entry_{name}(SeCpu*c){{return {f.name}(c);}}\n'
            (out/mode/(name + '.c')).write_text(text)
        if i % 200 == 0:
            print('LIFT', i, st, flush=True)
    st['seconds'] = time.monotonic() - t0
    agg['static_fast_instruction_fraction'] = agg['fast_instr'] / max(1, agg['instr'])
    agg['weighted_fast_instruction_fraction'] = agg['w_fast_instr'] / max(1.0, agg['w_instr'])
    (out/'hotroots.json').write_text(json.dumps(dict(stats=st, aggregate=agg, excluded=excluded[:50], top_legacy_final_mnemonics=mn.most_common(40), fast_block_size_hist=sorted(sizes.items()), runtime_sha256=runtime_sha), indent=1))
    print('HOTROOTS', json.dumps(st), json.dumps(agg))

if __name__ == '__main__':
    main()
