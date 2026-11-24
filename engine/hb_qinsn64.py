#!/usr/bin/env python3
"""C4b: EXECUTED ARM64 instruction counts per guest step for the hot-root shape benchmark
(docs/SE64-HOTROOTS.md). Consumes a qemu-aarch64 linux-user `-d in_asm,exec` log on stdin (or a
path) and never keeps it: the per-TB translation (in_asm hex bytes) is bound to executions
(`Trace 0: <hostpc> [flags/<guest vaddr>/...] sym`), so an aggregated count is enough and the
multi-GB raw trace can be discarded.

  zcat q_va.log.gz | hb_qinsn64.py - ranges.txt bench-res.txt
  hb_qinsn64.py q_va.log ranges.txt qres_va.txt > qinsn_va.tsv

Why in_asm and not the exec log alone: qemu's exec line carries the guest pc but NOT the number of
guest instructions in the block, and this qemu build has no capstone disassembler (it dumps the TB's
raw little-endian instruction words as `OBJD-T:` hex), so the block's byte length -> insn count comes
from that hex. Instruction KINDS (bl/blr calls, ldar/stlr ordered accesses, barriers, branches) are
decoded from the same words with fixed A64 masks -- no disassembler needed.

Rows: per body range (from `bench_hotroots64.py ranges`) the executed insns, the executed call /
ordered-access counts and the harness-reported guest steps of the SAME run; totals for bodies and for
everything else (harness, CRT, dispatch) as the init/dispatch baseline that is NOT attributed.
"""
import bisect, re, sys

# A64 instruction classes, masked on the little-endian 32-bit word.
M_CALL = ((0xFC000000, 0x94000000),      # BL imm26
          (0xFFFFFC1F, 0xD63F0000),      # BLR Xn
          (0xFFFFFC1F, 0xD73F0800),      # BLRAA
          (0xFFFFFC1F, 0xD73F0C00))      # BLRAB
M_BRANCH = ((0xFC000000, 0x14000000),    # B imm26
            (0xFF000010, 0x54000000),    # B.cond
            (0x7E000000, 0x34000000),    # CBZ/CBNZ
            (0x7E000000, 0x36000000),    # TBZ/TBNZ
            (0xFFFFFC1F, 0xD61F0000),    # BR Xn
            (0xFFFFFC1F, 0xD65F0000),    # RET
            (0xFFFFFC1F, 0xD71F0800),    # BRAA
            (0xFFFFFC1F, 0xD71F0C00))    # BRAB
M_LDAR = ((0x3FFFFC00, 0x08DFFC00),)     # LDAR/LDARB/LDARH
M_STLR = ((0x3FFFFC00, 0x089FFC00),)     # STLR/STLRB/STLRH
M_LDAPR = ((0x3F3FFC00, 0x383FC000),)    # LDAPR/LDAPRB/LDAPRH
M_RMW = ((0x3F200000, 0x38200000),       # LDADD/LDCLR/LDEOR/LDSET/LDSMAX/... and SWP
         (0x3FA07C00, 0x08A07C00),       # CAS/CASA/CASL/CASAL
         (0x3FA07C00, 0x08E07C00))       # CASP/CASPA/CASPL/CASPAL
M_BARRIER = ((0xFFFFF09F, 0xD503309F),   # DSB
             (0xFFFFF0FF, 0xD50330BF),   # DMB
             (0xFFFFF0FF, 0xD5033FDF))   # ISB
KINDS = ('insn', 'call', 'branch', 'ldar', 'stlr', 'ldapr', 'rmw', 'barrier')
ELF = None


def classify(w):
    k = [1, 0, 0, 0, 0, 0, 0, 0]
    for m, v in M_CALL:
        if w & m == v:
            k[1] = 1
            return k
    for m, v in M_BRANCH:
        if w & m == v:
            k[2] = 1
            return k
    for i, tbl in ((3, M_LDAR), (4, M_STLR), (5, M_LDAPR), (6, M_RMW), (7, M_BARRIER)):
        for m, v in tbl:
            if w & m == v:
                k[i] = 1
                return k
    return k


RE_ADDR = re.compile(r'^(0x[0-9a-f]+):\s*$')


class Elf:
    """Minimal PT_LOAD vaddr -> file offset map for validating in_asm blocks against the binary."""

    def __init__(self, path):
        import struct
        self.data = open(path, 'rb').read()
        d = self.data
        phoff, = struct.unpack_from('<Q', d, 0x20)
        phentsize, phnum = struct.unpack_from('<HH', d, 0x36)
        self.segs = []
        for i in range(phnum):
            o = phoff + i * phentsize
            p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz = struct.unpack_from('<IIQQQQQ', d, o)
            if p_type == 1 and p_filesz:
                self.segs.append((p_vaddr, p_filesz, p_offset))
        self.segs.sort()

    def bytes_at(self, va, n):
        for vaddr, filesz, off in self.segs:
            if vaddr <= va and va + n <= vaddr + filesz:
                return self.data[off + (va - vaddr):off + (va - vaddr) + n]
        return None



def parse(fp):
    """-> (per-TB static kinds by guest vaddr, exec count by guest vaddr, block stats)."""
    tb = {}            # vaddr -> kinds tuple
    ex = {}            # vaddr -> executions
    pend = None        # (addr, hexchunks) of the block being read
    stats = {'blocks': 0, 'unbound_blocks': 0, 'exec_lines': 0, 'mispair': 0, 'reprint': 0,
             'not_branch_end': 0, 'elf_mismatch': 0}
    for line in fp:
        if line.startswith('OBJD-T: '):
            if pend is not None:
                pend[1].append(line[8:].strip())
            continue
        if line.startswith('IN: '):
            pend = [None, []]
            continue
        if line.startswith('Trace '):
            # 'Trace 0: <hostpc> [<flags>/<guest vaddr>/<sizeflags>/<cs_base>] <sym>'
            lb = line.find('[')
            rb = line.find(']', lb)
            f = line[lb + 1:rb].split('/')
            if lb < 0 or rb < 0 or len(f) < 2:
                continue
            stats['exec_lines'] += 1
            va = int(f[1], 16)
            ex[va] = ex.get(va, 0) + 1
            if pend is not None:
                addr, chunks = pend
                if addr is not None:
                    b = bytes.fromhex(''.join(chunks))
                    if len(b) % 4:
                        stats['mispair'] += 1
                    ks = [0] * 8
                    last = None
                    for i in range(0, len(b) - 3, 4):
                        w = int.from_bytes(b[i:i + 4], 'little')
                        last = w
                        for j, v in enumerate(classify(w)):
                            ks[j] += v
                    if ELF is not None and ELF.bytes_at(va, len(b)) != b:
                        stats['elf_mismatch'] += 1
                    if last is not None and not classify(last)[2]:
                        stats['not_branch_end'] += 1
                    if addr != va:          # block address must be the exec pc it belongs to
                        stats['mispair'] += 1
                        addr = va
                    old = tb.get(addr)
                    ks = tuple(ks)
                    if old is None:
                        tb[addr] = ks
                        stats['blocks'] += 1
                    elif old != ks:
                        stats['reprint'] += 1
                else:
                    stats['unbound_blocks'] += 1
                pend = None
            continue
        if line.startswith('----------------') or line.startswith('Linking TBs') or not line.strip():
            continue
        m = RE_ADDR.match(line.rstrip('\n'))
        if m and pend is not None:
            pend[0] = int(m.group(1), 16)
    stats['unbound_blocks'] += 1 if pend is not None else 0
    return tb, ex, stats


SELFTEST = [
    (0x94000000, 'call'), (0x97FFFFFF, 'call'),          # BL imm26
    (0xD63F0000, 'call'), (0xD63F0160, 'call'),          # BLR Xn (Rn=11)
    (0x14000000, 'branch'), (0x54000000, 'branch'),      # B, B.cond
    (0x34000000, 'branch'), (0x36000000, 'branch'),      # CBZ/CBNZ, TBZ/TBNZ
    (0xD65F03C0, 'branch'), (0xD61F0000, 'branch'),      # RET, BR
    (0xC8DFFC00, 'ldar'), (0x08DFFC00, 'ldar'),          # LDAR Xn/Xn, LDARB
    (0x48DFFC00, 'ldar'),                                # LDARH
    (0xC89FFC00, 'stlr'), (0x089FFC00, 'stlr'),          # STLR/STLRB
    (0xB8BFC000, 'ldapr'),                               # LDAPR Wt
    (0xB8200000, 'rmw'), (0xB8208000, 'rmw'),            # LDADD, SWP
    (0x08A07C00, 'rmw'),                                 # CAS
    (0xD5033BBF, 'barrier'), (0xD50339BF, 'barrier'),    # DMB ISH, DSB ISH
    (0xD5033FDF, 'barrier'),                             # ISB
    (0x91000400, None), (0xF9400000, None), (0xAA0103E0, None),   # ADD/LDR/MOV must stay plain
]


def selftest():
    idx = {'call': 1, 'branch': 2, 'ldar': 3, 'stlr': 4, 'ldapr': 5, 'rmw': 6, 'barrier': 7}
    bad = 0
    for w, want in SELFTEST:
        k = classify(w)
        got = [n for n, i in idx.items() if k[i]]
        got = got[0] if got else None
        if got != want:
            bad += 1
            print('FAIL 0x%08x want %s got %s' % (w, want, got))
    # log-parser contract: a well-formed log binds, a shifted/mismatched one is detected
    import io
    good = ('----------------\nIN: a\n0x00001000:  \nOBJD-T: 00000014c0035fd6\n\n'
            'Trace 0: 0x1554b1600100 [81009331/0000000000001000/00000001/00000000] a\n'
            'Trace 0: 0x1554b1600100 [81009331/0000000000001000/00000001/00000000] a\n')
    tb, ex, st = parse(io.StringIO(good))
    ok = (tb.get(0x1000) is not None and tb[0x1000][0] == 2 and tb[0x1000][2] == 2
          and ex.get(0x1000) == 2 and st['mispair'] == 0 and st['unbound_blocks'] == 0)
    if not ok:
        bad += 1
        print('FAIL parser: %r %r' % (tb, st))
    for name, log, key in (('mispair', good.replace('/0000000000001000/', '/0000000000002000/'), 'mispair'),
                           ('truncated', good.replace('00000014c0035fd6', '0000001460'), 'mispair')):
        tb2, ex2, st2 = parse(io.StringIO(log))
        if st2[key] == 0:
            bad += 1
            print('FAIL mutant %s not detected: %r' % (name, st2))
    print('%d/%d cases pass (instruction classes + log parser + 2 mutants)'
          % (len(SELFTEST) + 3 - bad, len(SELFTEST) + 3))
    return 1 if bad else 0


def main():
    global ELF
    if sys.argv[1:2] == ['--selftest']:
        sys.exit(selftest())
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    for a in sys.argv[1:]:
        if a.startswith('--elf='):
            ELF = Elf(a[6:])
    log = sys.stdin if args[0] == '-' else open(args[0], 'r', errors='replace')
    ranges, res = args[1], args[2]
    rs = []
    for line in open(ranges):
        lo, hi, name = line.split()
        rs.append((int(lo, 16), int(hi, 16), name))
    rs.sort()
    los = [r[0] for r in rs]
    steps = {}
    for line in open(res):
        p = line.split()
        if p and re.fullmatch(r'[0-9a-f]{9,16}', p[0]) and len(p) > 2:
            steps['se_f_' + p[0]] = int(p[2])
    tb, ex, stats = parse(log)
    agg = {r[2]: [0] * 8 for r in rs}
    outside = [0] * 8
    missing = 0
    for va, n in ex.items():
        ks = tb.get(va)
        if ks is None:
            missing += 1
            continue
        i = bisect.bisect_right(los, va) - 1
        if i >= 0 and va < rs[i][1]:
            t = agg[rs[i][2]]
        else:
            t = outside
        for j in range(8):
            t[j] += ks[j] * n
    print('body\tsteps\t' + '\t'.join(KINDS) + '\tinsn/step\tcall/step\tldar/step\tstlr/step')
    tot = [0] * 8
    tsteps = 0
    for lo, hi, name in rs:
        k = agg[name]
        s = steps.get(name, 0)
        tsteps += s
        for j in range(8):
            tot[j] += k[j]
        print('%s\t%d\t%s\t%.2f\t%.3f\t%.3f\t%.3f' % (
            name[5:], s, '\t'.join(str(x) for x in k),
            k[0] / s if s else 0.0, k[1] / s if s else 0.0,
            (k[3] + k[5] + k[6]) / s if s else 0.0, k[4] / s if s else 0.0))
    print('BODIES\t%d\t%s\t%.2f\t%.3f\t%.3f\t%.3f' % (
        tsteps, '\t'.join(str(x) for x in tot),
        tot[0] / tsteps if tsteps else 0.0, tot[1] / tsteps if tsteps else 0.0,
        (tot[3] + tot[5] + tot[6]) / tsteps if tsteps else 0.0, tot[4] / tsteps if tsteps else 0.0))
    print('OUTSIDE_baseline\t0\t%s' % '\t'.join(str(x) for x in outside), file=sys.stdout)
    print('# stats blocks=%d exec_lines=%d unbound_blocks=%d mispair=%d reprint=%d unknown_exec_vaddrs=%d'
          ' not_branch_end=%d elf_mismatch=%d'
          % (stats['blocks'], stats['exec_lines'], stats['unbound_blocks'], stats['mispair'],
             stats['reprint'], missing, stats['not_branch_end'], stats['elf_mismatch']), file=sys.stderr)


if __name__ == '__main__':
    main()
