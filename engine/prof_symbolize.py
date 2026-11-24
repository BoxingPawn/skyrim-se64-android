#!/usr/bin/env python3
"""Offline symbolizer for SE64 turn profiling (execution.h SE64_TURN_PROFILE=2).

Given one or more run directories (driver.log plus bodies/*.so and the driver
binary), maps samples to se_f_<guest address> body functions and runtime
helpers and prints a flat profile, a per-guest-function table and a
"time to menu" phase breakdown (lifted code, imports, runtime, D3D11, I/O,
waits).

Two input formats are understood:
- NEW (this branch): prof_mod/prof_body/prof_agg/prof_lost lines carry module
  load bases, body dlopen fd->guest target, per-sample tid, held flag and wall
  ms, so attribution is exact and unstripped/stripped modules both resolve.
- OLD (existing se64-fp64/native-local/asset-local-*/driver.log runs): the
  previous sampler printed turn_hot (cumulative dladdr symbol counts, no
  module identity: colliding off_XXXX buckets, callers always '?') and
  turn_profile (cumulative per-tid held/wait). Those are parsed with their
  limits reported, which is what motivated the new format.

Samples are wall-clock: one sample = 2 ms of one host thread, held or idle.
No game bytes are read; body DSOs are opened only for their symbol tables.
"""
import argparse
import bisect
import json
import os
import re
import struct
import sys
from collections import Counter
from pathlib import Path

TICK_MS = 2  # sampler period in execution.h
IO_NAMES = re.compile(r'^(__(read|write|open|open64|read64|write64|lseek|lseek64|close|fxstat|xstat|stat|mmap|mmap64|munmap|pread|pwrite)|read|write|open|close|lseek|fopen|fread|fwrite|fseek|malloc|free|calloc|realloc|memcpy|memmove|memset)$')
WAIT_NAMES = re.compile(r'nanosleep|futex|cond_wait|sched_yield|pthread_(cond|mutex)|clock_nanosleep|__pthread_', re.I)
D3D_NAMES = re.compile(r'dxvk|D3D11|d3d11|vulkan|spirv|llvmpipe|mesa|nir_|radv|wsi', re.I)
LIFTED = 'lifted_guest_code'
try:                                    # optional: guest symbol names (guest_symbols64.py)
    import guest_symbols64 as _gs
except Exception:
    _gs = None
_GUEST_LABEL = {}


def guest_label(target):
    """'se_f_<hex>' plus the guest name from the private symbol file (if built).

    guest_symbols64.load() reads only the TSV (never the game exe); if the file
    is missing the label is unchanged, so profiling works without symbols.
    """
    lab = 'se_f_%x' % target
    if lab not in _GUEST_LABEL:
        nm = None
        if _gs is not None:
            try:
                nm = _gs.load().name(target)
            except Exception:
                nm = None
        _GUEST_LABEL[lab] = '%s %s' % (lab, nm) if nm else lab
    return _GUEST_LABEL[lab]
BUCKETS = (LIFTED, 'body_lookup_loader', 'imports', 'runtime_helpers', 'd3d11_gpu_side', 'io_libc', 'waits_turn_idle', 'other_unknown')


def classify(label, held=False):
    if label.startswith('unresolved_'):
        return 'other_unknown'
    if label.startswith('se_f_'):
        return LIFTED
    if label.startswith(('se_body_', 'child_body_', 'body_dispatch')):
        return 'body_lookup_loader'
    if WAIT_NAMES.search(label):
        return 'waits_turn_idle'
    if IO_NAMES.search(label.split('+')[0]):
        return 'io_libc'
    if D3D_NAMES.search(label):
        return 'd3d11_gpu_side'
    if 'import' in label.lower():
        return 'imports'
    if label.startswith('se_') or '+0x' not in label:
        return 'runtime_helpers'
    return 'other_unknown'


class Elf:
    """Minimal ELF64 little-endian .symtab/.dynsym reader (no dependencies)."""

    def __init__(self, path):
        self.ok = False
        self.values = []
        self.names = []
        try:
            data = Path(path).read_bytes()
        except OSError:
            return
        if len(data) < 64 or data[:4] != b'\x7fELF' or data[4] != 2 or data[5] != 1:
            return
        shoff = struct.unpack_from('<Q', data, 40)[0]
        shentsize = data[58]
        shnum = struct.unpack_from('<H', data, 60)[0]
        sections = []
        for i in range(shnum):
            b = data[shoff + i * shentsize:shoff + (i + 1) * shentsize]
            if len(b) < shentsize:
                return
            sections.append(struct.unpack_from('<IIQQQQIIQQ', b, 0))
        best = None
        for sec in sections:
            if sec[1] == 2 and sec[4]:  # SHT_SYMTAB with a linked strtab
                best = sec
                break
        if best is None:
            for sec in sections:
                if sec[1] == 11 and sec[4]:  # SHT_DYNSYM fallback
                    best = sec
                    break
        if best is None:
            return
        strtab = sections[best[6]]
        strings = data[strtab[4]:strtab[4] + strtab[5]]
        entries = data[best[4]:best[4] + best[5]]
        rows = []
        for i in range(0, len(entries) - 23, 24):
            (noff, info, other, shndx, value, size) = struct.unpack_from('<IBBHQQ', entries, i)
            if shndx == 0 or value == 0:
                continue
            end = strings.find(b'\0', noff)
            name = strings[noff:end].decode('utf-8', 'replace')
            if name:
                rows.append((value, size, name))
        rows.sort()
        self.values = [r[0] for r in rows]
        self.names = rows
        self.ok = bool(rows)

    def lookup(self, off):
        if not self.ok or off is None:
            return None
        i = bisect.bisect_right(self.values, off) - 1
        if i < 0:
            return None
        return self.names[i][2]

    def inside(self, off):
        """Symbol name only if off is strictly inside a sized symbol (text attribution)."""
        if not self.ok or off is None:
            return None
        i = bisect.bisect_right(self.values, off) - 1
        if i < 0:
            return None
        value, size, name = self.names[i]
        if size and value <= off < value + size:
            return name
        return None


RE_MOD = re.compile(r'^prof_mod id=(\d+) base=(0x[0-9a-f]+) path=(.*)$')
RE_BODY = re.compile(r'^prof_body fd=(\d+) target=(0x[0-9a-f]+)$')
RE_AGG = re.compile(r'^prof_agg end_ms=(\d+) tid=(-?\d+) held=(\d+) mod=(\d+) off=(0x[0-9a-f]+) n=(\d+)$')
RE_LOST = re.compile(r'^prof_lost tid=(-?\d+) n=(\d+)$')
RE_TOKEN = re.compile(r'^([A-Za-z_][A-Za-z0-9_.$]*)=(\d+)$')
RE_TURN_TID = re.compile(r'tid(\d+)=held(\d+)ms/wait(\d+)ms/n(\d+)')
RE_BODY_LOADED = re.compile(r'^body_loaded64 index=\d+ target=(0x[0-9a-f]+)')
RE_BODY_REQ = re.compile(r'^body_request64 ')


def parse_new(lines):
    mods = {}
    body_by_fd = {}
    samples = []  # (end_ms, tid, held, mod, off, n)
    lost = 0
    for line in lines:
        m = RE_MOD.match(line)
        if m:
            mods[int(m.group(1))] = {'base': int(m.group(2), 16), 'path': m.group(3)}
            continue
        m = RE_BODY.match(line)
        if m:
            body_by_fd[int(m.group(1))] = int(m.group(2), 16)
            continue
        m = RE_AGG.match(line)
        if m:
            samples.append((int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5), 16), int(m.group(6))))
            continue
        m = RE_LOST.match(line)
        if m:
            lost += int(m.group(2))
    return mods, body_by_fd, samples, lost


def parse_old(lines):
    hot = []  # per line: only the old top-40 printout (rows rotate between lines)
    merged = {}  # per name: value from the LATEST line containing it (counters keep growing while a name rotates out of the printout)
    turn = []  # cumulative {tid: (held_ms, wait_ms, n)} per line
    torn = 0  # old sampler printed one fprintf per row, so other threads tore lines mid-print
    bodies = 0
    requests = 0
    for line in lines:
        if line.startswith('turn_hot '):
            d = {}
            for tok in line.split()[1:]:
                m = RE_TOKEN.match(tok)
                if not m:  # interleaved foreign text: stop at the tear
                    if d:
                        torn += 1
                    break
                if m.group(1) != 'samples':
                    d[m.group(1)] = int(m.group(2))
            if d:
                hot.append(d)
                merged.update(d)
            continue
        if line.startswith('turn_profile'):
            d = {}
            for m in RE_TURN_TID.finditer(line):
                d[int(m.group(1))] = (int(m.group(2)), int(m.group(3)), int(m.group(4)))
            turn.append(d)
        elif RE_BODY_LOADED.match(line):
            bodies += 1
        elif RE_BODY_REQ.match(line):
            requests += 1
    return hot, merged, turn, bodies, requests, torn


def module_candidates(run_dir, path, target=None, private_base=None, module_root=None):
    """Find the exact captured module before considering host system libraries.

    /proc/self/fd paths belong to the exited process, so resolve those through
    the loader's fd->target log and the private run's body files. Container
    /private paths are relative to --private-base. --module-root contains copies
    of libraries from the run image, preserving their absolute paths.
    """
    run_dir = Path(run_dir)
    if target is not None:
        yield from sorted((run_dir / 'bodies').glob('*-%016x.so' % target))
    if private_base is not None and path.startswith('/private/'):
        yield Path(private_base) / path[len('/private/'):]
    if module_root is not None and path.startswith('/'):
        yield Path(module_root) / path.lstrip('/')
    yield run_dir / 'dxgi' / os.path.basename(path)
    # An explicitly captured image must not silently use a different host libc.
    if module_root is None and not path.startswith(('/proc/self/fd/', '/private/')):
        yield Path(path)


def symbolize_new(run_dir, mods, body_by_fd, samples, driver_elf, driver_names,
                  private_base=None, module_root=None):
    module_elves = {}
    labels = {}
    flat = Counter()
    flat_idle = Counter()
    bucket = Counter()
    bucket_idle = Counter()
    guest = Counter()
    per_tid_held = Counter()
    per_tid_idle = Counter()
    timeline = []  # (end_ms, bucket Counter)
    cur_end = None
    cur_bucket = Counter()
    for (end_ms, tid, held, mod, off, n) in samples:
        modrec = mods.get(mod, {'base': 0, 'path': '?'})
        path = modrec['path']
        target = None
        m = re.search(r'/proc/self/fd/(\d+)', path)
        if m and int(m.group(1)) in body_by_fd:
            target = body_by_fd[int(m.group(1))]
        else:
            m = re.match(r'^([0-9a-f]{16})\.so$', os.path.basename(path))
            if m:
                target = int(m.group(1), 16)
        if os.path.basename(path) in driver_names:
            label = driver_elf.inside(off) if driver_elf.ok else None
            if label is None:
                label = 'unresolved_%s+0x%x' % (os.path.basename(path), off)
        else:
            base = os.path.basename(path) or path
            sym = None
            key = (path, target)
            if key not in module_elves:
                module_elves[key] = None
                for cand in module_candidates(run_dir, path, target, private_base, module_root):
                    try:
                        if cand.exists() and cand.is_file():
                            e = Elf(cand)
                            if e.ok:
                                module_elves[key] = e
                                break
                    except OSError:
                        pass
            elf = module_elves[key]
            if elf:
                sym = elf.inside(off)
            if sym and sym.startswith('se_f_'):
                try:
                    sym = guest_label(int(sym[5:], 16))
                except ValueError:
                    pass
            label = sym if sym else ('unresolved_%s+0x%x' % (base, off))
        key = (mod, off, label)
        if key not in labels:
            labels[key] = label
        label = labels[key]
        b = classify(label, held)
        if held:
            flat[label] += n
            bucket[b] += n
            per_tid_held[tid] += n
            if label.startswith('se_f_'):
                guest[label] += n
        else:
            flat_idle[label] += n
            bucket_idle[b] += n
            per_tid_idle[tid] += n
        if end_ms != cur_end:
            if cur_end is not None:
                timeline.append((cur_end, cur_bucket))
            cur_end = end_ms
            cur_bucket = Counter()
        cur_bucket[b] += n
    if cur_end is not None:
        timeline.append((cur_end, cur_bucket))
    return flat, flat_idle, bucket, bucket_idle, guest, per_tid_held, per_tid_idle, timeline


def report(run, flat, flat_idle, bucket, bucket_idle, guest, per_tid_held, per_tid_idle, timeline, lost, total, menu_ms, top):
    out = []
    w = out.append
    w('== %s' % run)
    w('samples=%d (%d lost) threads_sampled=%d; nominal period=%d ms, summed thread samples are not process wall time' % (total, lost, len(set(per_tid_held) | set(per_tid_idle)), TICK_MS))
    held_total = sum(per_tid_held.values())
    idle_total = sum(per_tid_idle.values())
    w('held(turn running)=%d idle(waiting)=%d held_sample_share=%.1f%% (not execution-turn wall utilization)' % (held_total, idle_total, 100.0 * held_total / max(1, held_total + idle_total)))
    w('-- per-thread held/idle split (samples ~= ms/2)')
    for tid in sorted(set(per_tid_held) | set(per_tid_idle), key=lambda t: -(per_tid_held[t] + per_tid_idle[t]))[:20]:
        h, i = per_tid_held[tid], per_tid_idle[tid]
        w('  tid%-8d held=%-8d idle=%-8d held_share=%.1f%%' % (tid, h, i, 100.0 * h / max(1, h + i)))
    w('-- flat profile top %d (held | idle)' % top)
    for label, n in flat.most_common(top):
        w('  %-70s %8d %8d  %5.1f%%' % (label[:70], n, flat_idle.get(label, 0), 100.0 * n / max(1, held_total)))
    w('-- per-guest-function table (lifted bodies, held samples) top %d' % top)
    gtotal = sum(guest.values())
    for label, n in guest.most_common(top):
        w('  %-58s %8d  %5.1f%% of lifted' % (label[:58], n, 100.0 * n / max(1, gtotal)))
    w('-- bucket breakdown (held | idle; one sample = %d ms)' % TICK_MS)
    for b in BUCKETS:
        w('  %-18s %8d (%6.1f s) | %8d (%6.1f s)' % (b, bucket[b], bucket[b] * TICK_MS / 1000.0, bucket_idle[b], bucket_idle[b] * TICK_MS / 1000.0))
    if menu_ms is not None and timeline:
        pre = Counter()
        post = Counter()
        for (end_ms, cb) in timeline:
            dst = pre if end_ms <= menu_ms else post
            for b, n in cb.items():
                dst[b] += n
        w('-- time to menu (anchor %.0f ms): before/after anchor' % menu_ms)
        for b in BUCKETS:
            w('  %-18s before=%8d after=%8d' % (b, pre[b], post[b]))
    return out


def resolve_old(merged, driver_elf, ambiguous_below=0x10000):
    """Old-format off_XXXX keys are offsets with NO module identity (the sampler kept
    only dladdr names; static symbols are invisible to dladdr, so every lifted body
    and static runtime helper showed up as an offset bucket). The driver .symtab has
    them; an offset that lands strictly inside a sized driver symbol is attributed to
    it. Offsets below ambiguous_below may equally belong to body DSOs or libc text
    (their text starts low), so those stay unattributed rather than guessed."""
    final = {}
    resolved = 0
    for label, n in merged.items():
        if label.startswith('off_'):
            off = int(label[4:], 16)
            sym = driver_elf.inside(off) if driver_elf is not None and driver_elf.ok else None
            if sym is not None and off >= ambiguous_below:
                final[sym] = final.get(sym, 0) + n
                resolved += n
                continue
        final[label] = final.get(label, 0) + n
    return final, resolved


def report_old(run, hot, merged, turn, bodies, requests, torn, top, driver_elf=None):
    out = []
    w = out.append
    w('== %s (OLD sampler format: dladdr names only, no module identity)' % run)
    if not hot:
        w('  no turn_hot lines; nothing to profile')
        return out
    final, resolved = resolve_old(merged, driver_elf)
    if resolved:
        w('driver symtab resolved %d samples of unnamed off_XXXX buckets (offsets that also fit body DSOs/libc stay unattributed)' % resolved)
    total = sum(final.values())
    w('cumulative samples=%d sampler_windows=%d turn_profile_windows=%d bodies_loaded=%d body_requests=%d torn_turn_hot_lines=%d' % (total, len(hot), len(turn), bodies, requests, torn))
    if torn:
        w('torn turn_hot lines: the old sampler printed one fprintf per row while other threads wrote stderr; counts after a tear are undercounted')
    offbuckets = {k: v for k, v in final.items() if k.startswith('off_')}
    if offbuckets:
        w('unattributable off_XXXX (stripped modules, name collisions across DSOs): %d samples (%.1f%%) — fixed by the new sampler+symbolizer' % (sum(offbuckets.values()), 100.0 * sum(offbuckets.values()) / max(1, total)))
    bucket = Counter()
    guest = Counter()
    for label, n in final.items():
        bucket[classify(label)] += n
        if label.startswith('se_f_'):
            guest[label] += n
    w('-- flat profile top %d (cumulative; held/idle split NOT available in old format)' % top)
    for label, n in sorted(final.items(), key=lambda kv: -kv[1])[:top]:
        w('  %-70s %8d  %5.1f%%' % (label[:70], n, 100.0 * n / max(1, total)))
    w('-- per-guest-function table (se_f_<guest target>) top %d' % top)
    for label, n in sorted(guest.items(), key=lambda kv: -kv[1])[:top]:
        w('  %-58s %8d' % (label[:58], n))
    w('-- bucket breakdown (CPU classification by symbol name; waits include the old fake clock_nanosleep holder samples)')
    for b in BUCKETS:
        w('  %-18s %8d (%6.1f s)' % (b, bucket[b], bucket[b] * TICK_MS / 1000.0))
    if len(turn) >= 2:
        w('-- per-30s-window held/wait deltas (turn_profile; the clock-based cross-check)')
        for i in range(1, len(turn)):
            a, b = turn[i - 1], turn[i]
            held = sum(max(0, b[t][0] - a.get(t, (0, 0, 0))[0]) for t in b)
            waits = sum(max(0, b[t][1] - a.get(t, (0, 0, 0))[1]) for t in b)
            w('  window %02d: held=%6d ms wait=%6d ms held_share=%.1f%%' % (i, held, waits, 100.0 * held / max(1, held + waits)))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('runs', nargs='+', help='run directories containing driver.log')
    ap.add_argument('--driver', default=None, help='driver ELF (default <run>/child-local-driver)')
    ap.add_argument('--private-base', help='host path mounted as /private in this run')
    ap.add_argument('--module-root', help='captured run-image libraries with original absolute paths')
    ap.add_argument('--top', type=int, default=25)
    ap.add_argument('--menu-ms', type=float, default=None, help='wall-ms anchor (new format) for the time-to-menu split')
    ap.add_argument('--menu-line', default=None, help='regex; its first match anchors the menu (old format: window estimate)')
    ap.add_argument('--json', default=None, help='write machine-readable summary here')
    args = ap.parse_args()
    summary = []
    for run in args.runs:
        p = Path(run)
        log = p / 'driver.log'
        if not log.exists():
            print('no driver.log in %s' % p, file=sys.stderr)
            continue
        lines = log.read_text(errors='replace').splitlines()
        mods, body_by_fd, samples, lost = parse_new(lines)
        driver_path = args.driver or (p / 'child-local-driver')
        driver_elf = Elf(driver_path)
        driver_names = {os.path.basename(str(driver_path)), 'child-local-driver'}
        if samples:
            menu_ms = args.menu_ms
            if menu_ms is None and args.menu_line:
                print('note: --menu-line cannot be timed without sample timestamps; use --menu-ms', file=sys.stderr)
            flat, flat_idle, bucket, bucket_idle, guest, th, ti, timeline = symbolize_new(p, mods, body_by_fd, samples, driver_elf, driver_names, args.private_base, args.module_root)
            total = sum(flat.values()) + sum(flat_idle.values())
            out = report(p.name, flat, flat_idle, bucket, bucket_idle, guest, th, ti, timeline, lost, total, menu_ms, args.top)
            summary.append({'run': p.name, 'format': 'new', 'samples': total, 'lost': lost, 'buckets_held': dict(bucket), 'buckets_idle': dict(bucket_idle), 'buckets_held_fraction': {k:v/max(1,sum(bucket.values())) for k,v in bucket.items()}, 'flat_held': dict(flat), 'flat_idle': dict(flat_idle), 'wall_time_fractions_available': False, 'guest_functions': len(guest), 'threads': len(set(th) | set(ti))})
        else:
            hot, merged, turn, bodies, requests, torn = parse_old(lines)
            menu_idx = None
            if args.menu_line:
                rx = re.compile(args.menu_line)
                seen = 0
                for line in lines:
                    if line.startswith('turn_profile'):
                        seen += 1
                    elif rx.search(line):
                        menu_idx = seen
                        break
            out = report_old(p.name, hot, merged, turn, bodies, requests, torn, args.top, driver_elf)
            if menu_idx is not None:
                out.append('-- menu marker after turn_profile window %d (~%d s into the sampled run)' % (menu_idx, menu_idx * 30))
            guest_old = {k: v for k, v in resolve_old(merged, driver_elf)[0].items() if k.startswith('se_f_')}
            summary.append({'run': p.name, 'format': 'old', 'sampler_windows': len(hot), 'torn_turn_hot_lines': torn, 'bodies_loaded': bodies, 'menu_window': menu_idx, 'guest_functions': len(guest_old), 'guest_top': sorted(guest_old.items(), key=lambda kv: -kv[1])[:25]})
        print('\n'.join(out))
        print()
    if args.json:
        Path(args.json).write_text(json.dumps(summary, indent=2) + '\n')


if __name__ == '__main__':
    main()
