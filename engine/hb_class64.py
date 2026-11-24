#!/usr/bin/env python3
"""C5 (docs/SE64-LEANCODE.md): classify the ARM64 instructions of a compiled hot body by
source class, per guest instruction.

  hb_class64.py <body.c> <body.s> [--per-gi]

The .s must be produced with -g so every instruction carries a .loc (file,line) in its
comment; that is the only attribution mechanism used (no heuristics on mnemonics). Classes
are decided by the *source text of the attributed line*, whether that line is in the body
(one guest instruction each) or in an always_inline helper header (inlined into the body).

Every instruction of the se_f_* function is counted once; instructions without a .loc are
counted as 'no_line' so the total always equals the disassembled instruction count.
"""
import re, sys
from collections import Counter, defaultdict

BODY_GUEST = re.compile(r'^L_([0-9a-f]+):')

# order matters: first match wins
BODY_RULES = [
    ('play_guard',     re.compile(r'se_play_slow64|se_loc_enter64|se_play_enter64|SE_EPOCH_TICKET_NONE64\)\s*;')), 
    ('error_check',    re.compile(r'c->error')),
    ('mem_access',     re.compile(r'se_region_site_se_(?:load|store|vload|vstore)|se_cached_tls_se_(?:load|store|vload|vstore)|se_load\(|se_store\(|se_vload|se_vstore|se_cached_tls_se_ptr')),
    ('step_observer',  re.compile(r'se_step\(|se_safepoint|observe64|se_papyrus|se_turn')),
    ('callret',        re.compile(r'\bse_call|se_ret|se_tail|se_body_bundle|se_dispatch|se_indirect')),
    ('fp_helper',      re.compile(r'se_fp|se_fpi\(')),
    ('flags_read',     re.compile(r'se_cond|se_carry|se_setcc|se_cmov')),
    ('flags_write',    re.compile(r'\bse_(?:add|sub|logic|incdec|shift|rotate|imul|mul|div|bts|bsf|bsr)\(')),
    ('reg_access',     re.compile(r'\bse_reg\(|\bse_put\(|c->r\[')),
]

HDR_RULES = [
    ('flags_compute',  re.compile(r'flags')),
    ('mem_pointer',    re.compile(r'epoch|region_site|win_|delta|rspan|wspan|c->cpu|region_count')),
    ('reg_helpers',    re.compile(r'se_mask|>>shift|<<shift|c->r\[')),
    ('step_observer',  re.compile(r'step|safepoint|observer|trace|yield')),
    ('mem_access',     re.compile(r'se_ptr|memcpy|memset|region|load|store|p\[|uint8_t\*')),
    ('error_check',    re.compile(r'c->error|goto slow|goto exact')),
    ('fp_helper',      re.compile(r'fp_|SE_FP|MXCSR|mxcsr|float|double')),
]


def parse_files(s):
    files = {}
    for line in s.splitlines():
        m = re.match(r'\t\.file\t(\d+) (.*)$', line)
        if m:
            parts = re.findall(r'"([^"]*)"', m.group(2))
            path = ''.join(p + '/' if (i < len(parts) - 1 and not p.endswith('/')) else p
                           for i, p in enumerate(parts))
            files[int(m.group(1))] = path
    return files


def main():
    body_c, body_s = sys.argv[1], sys.argv[2]
    want_per_gi = '--per-gi' in sys.argv
    s = open(body_s, errors='replace').read()
    files = parse_files(s)
    cache = {}
    def srcline(fid, ln):
        p = files.get(fid)
        if not p:
            return ''
        if p not in cache:
            try:
                cache[p] = open(p, errors='replace').read().splitlines()
            except OSError:
                cache[p] = []
        arr = cache[p]
        return arr[ln - 1] if 0 < ln <= len(arr) else ''
    body_path = files.get(9, '')
    ngi = len(re.findall(r'case UINT64_C\(0x[0-9a-f]+\)', open(body_c, errors='replace').read()))
    cls = Counter()
    pergi = defaultdict(Counter)
    gi = None
    inbody = False
    cur = None
    for line in s.splitlines():
        m = re.match(r'\t\.loc\t(\d+) (\d+)(?: (\d+))?', line)
        if m:
            fid, ln = int(m.group(1)), int(m.group(2))
            txt = srcline(fid, ln).strip()
            if fid == 9:
                gm = BODY_GUEST.match(txt)
                if gm:
                    gi = gm.group(1)
                if not txt or txt.startswith('/*') or txt.startswith('//'):
                    cur = ('scaffold', gi)
                else:
                    cur = (next((n for n, r in BODY_RULES if r.search(txt)), 'other_op'), gi)
            else:
                base = files.get(fid, '').rsplit('/', 1)[-1]
                name = next((n for n, r in HDR_RULES if r.search(txt)), 'helper_other')
                cur = ('hdr:%s:%s' % (base, name), gi)
            continue
        if re.match(r'^se_f_[0-9a-f]+:', line):
            inbody = True
            continue
        if re.match(r'^\.Lfunc_end', line):
            inbody = False
            continue
        core = line.strip()
        if inbody and line[:1] == '\t' and core and core[0] not in './#@:' and not core.startswith('//'):
            name, g = cur if cur else ('no_line', None)
            cls[name] += 1
            pergi[g][name] += 1
    total = sum(cls.values())
    print('# %s  guest_instructions=%d  arm_insns=%d  insn/gi=%.1f' % (body_c.rsplit('/', 1)[-1], ngi, total, total / max(ngi, 1)))
    for name, n in cls.most_common():
        print('%-38s %7d  %5.1f%%  %6.2f/gi' % (name, n, 100.0 * n / max(total, 1), n / max(ngi, 1)))
    if want_per_gi:
        rows = []
        for g, c in pergi.items():
            if g is None:
                continue
            rows.append((sum(c.values()), g, c))
        rows.sort(reverse=True)
        print('## per guest instruction (top 15 by arm insns)')
        for n, g, c in rows[:15]:
            top = ', '.join('%s=%d' % (k, v) for k, v in c.most_common(6))
            print('  %s %4d  %s' % (g, n, top))
        ns = sorted(r[0] for r in rows)
        if ns:
            print('  gi_count=%d min=%d median=%d max=%d no_gi_insns=%d' % (
                len(ns), ns[0], ns[len(ns) // 2], ns[-1], sum(cls.values()) - sum(ns)))


if __name__ == '__main__':
    main()
