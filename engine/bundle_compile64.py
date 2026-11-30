#!/usr/bin/env python3
"""Uniform, bounded, content-addressed compilation of a private body bundle.

Run inside the compiler container, with inputs/compiler on local storage. No
optimization fallback: a timeout/failure leaves a checkpoint, never a mixed DSO.
The cache keys the *preprocessed* source, complete flags and compiler binary /
version / target. Thus changed transitive/system headers and -O flags cannot
silently reuse an incompatible object. Generated game material stays private.
"""
from __future__ import annotations

from android_build_profile64 import android_build_flags64
from tls_dlopen64 import require_dynamic_tls
from bundle_binding64 import local_function_flags64, local_function_profile64

import argparse
from concurrent.futures import ThreadPoolExecutor, wait, FIRST_COMPLETED
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import threading
import time


def digest(data):
    return hashlib.sha256(data).hexdigest()


def atomic_json(path, value):
    with tempfile.NamedTemporaryFile(mode='w', dir=path.parent, delete=False) as f:
        f.write(json.dumps(value, indent=2) + '\n')
        tmp = f.name
    os.replace(tmp, path)


def uniform_flags(opt):
    if opt not in ('0', '1', '2', 's', 'z'):
        raise ValueError('optimization must be 0, 1, 2, s or z')
    return ['-std=gnu11', '-O' + opt, '-ffp-contract=off', '-fno-fast-math',
            '-fno-strict-aliasing', '-pthread', '-fPIC',
            '-DSE64_TAIL_TRAMPOLINE=1']


def cache_key(preprocessed, flags, compiler):
    return digest(json.dumps({'format': 1, 'source': digest(preprocessed),
                             'flags': flags, 'compiler': compiler},
                            sort_keys=True, separators=(',', ':')).encode())


def compiler_identity(cc):
    binary = Path(shutil.which(cc[0]) or cc[0]).resolve()
    return {'argv': cc, 'binary_sha256': digest(binary.read_bytes()),
            'version': subprocess.check_output(cc + ['--version'], text=True),
            'target': subprocess.check_output(cc + ['-dumpmachine'], text=True).strip()}


def groups_for(src, entries, count, byte_limit, groupdir, baseline=None):
    """Split expensive units, keeping the original x87 TLS-sharing group intact."""
    groupdir.mkdir(parents=True, exist_ok=True)
    groups = []
    chunks = []
    if baseline is not None:
        by_target = {e['target']:e for e in entries}
        original = [e['target'] for e in baseline]
        if len(set(original)) != len(original) or any(t not in by_target for t in original):
            raise ValueError('partition baseline has duplicate or missing current targets')
        old = [by_target[t] for t in original]
        present = set(original)
        extra = [e for e in entries if e['target'] not in present]
        for segment in (old, extra):
            chunks.extend(segment[start:start+count] for start in range(0,len(segment),count))
    else:
        chunks = [entries[start:start+count] for start in range(0,len(entries),count)]
    for index, baseline in enumerate(chunks):
        rows = []
        x87 = False
        for entry in baseline:
            target = int(entry['target'], 16)
            body = src / ('body_%016x.c' % target)
            with body.open() as f:
                for line in f:
                    if '#include "x87_64.h"' in line:
                        x87 = True
                    if line.startswith('int '):
                        break
            rows.append((target, body.stat().st_size))
        batches, batch, size = [], [], 0
        for target, n in rows:
            if batch and not x87 and size + n > byte_limit:
                batches.append((batch, size))
                batch, size = [], 0
            batch.append(target)
            size += n
        if batch:
            batches.append((batch, size))
        for part, (targets, size) in enumerate(batches):
            path = groupdir / ('group_%06d_%03d.c' % (index, part))
            path.write_text(''.join('#include "body_%016x.c"\n' % t for t in targets))
            groups.append((path, targets, size))
    groups.append((src / 'bundle_table.c', [], (src / 'bundle_table.c').stat().st_size))
    return groups


def build(args):
    region_hoist=bool(getattr(args,'region_hoist',False))
    region_persist=bool(getattr(args,'region_persist',False))
    region_epoch=bool(getattr(args,'region_epoch',False)) or region_hoist or region_persist or bool(getattr(args,'region_fast',False))
    region_sites=bool(getattr(args,'region_sites',False)) or region_epoch
    if region_sites and getattr(args,'managed_identity',False):
        raise ValueError('--region-sites does not combine with --managed-identity')
    started = time.monotonic()
    bundle, out, cache = Path(args.bundle).resolve(), Path(args.output).resolve(), Path(args.cache).resolve()
    src = bundle / 'src'
    out.mkdir(parents=True, exist_ok=True)
    cache.mkdir(parents=True, exist_ok=True)
    manifest = json.loads((bundle / 'manifest.json').read_text())
    entries = manifest['entries']
    if len(entries) != manifest['count'] or len({e['target'] for e in entries}) != len(entries):
        raise ValueError('manifest count / duplicate targets')
    if digest((src / 'runtime.h').read_bytes()) != manifest['runtime_sha256']:
        raise ValueError('runtime snapshot differs from bundle manifest')
    managed=bool(getattr(args,'managed_identity',False))
    managed_report={'enabled':managed,'canonical_sources_unchanged':True}
    region_site_report={'enabled':region_sites,'epoch':region_epoch,'hoist':region_hoist,'persist':region_persist,**({'fast':True} if getattr(args,'region_fast',False) else {}),'hoisted':{'loops':0,'groups':0,'sites':0,'rejected_loops':0},'canonical_sources_unchanged':True,'sites':0,'slots':0,'functions':0}
    if region_sites:
        from cached_tls64 import cached_tls_header64,configure_cached_tls_module64
        from region_sites64 import module64 as site_module64,header64 as site_header64
        original_src=src;src=out/'region-sites-src';src.mkdir(exist_ok=True)
        runtime=(original_src/'runtime.h').read_text()
        cached_header,tls_names=cached_tls_header64(runtime)
        for path in sorted(original_src.iterdir()):
            if not path.is_file():continue
            target=src/path.name
            if path.name.startswith('body_') and path.suffix=='.c':
                text,_=site_module64(path.read_text(),False)
                text,_=configure_cached_tls_module64(text,tls_names)
                text,counts=site_module64(text,epoch=region_epoch,hoist=region_hoist,persist=region_persist)
                for key in ('sites','slots','functions'):region_site_report[key]+=counts[key]
                for key in region_site_report['hoisted']:region_site_report['hoisted'][key]+=counts.get('hoist',{}).get(key,0)
                target.write_text(text)
            else:target.write_bytes(path.read_bytes())
        companion=Path(__file__).resolve().with_name('region_sites64.h')
        (src/'region_sites64.h').write_bytes(companion.read_bytes())
        (src/'cached_tls_helpers64.h').write_text(cached_header)
        # Cached helper generation includes this optional companion by name.
        (src/'region_lookup64.h').write_bytes(Path(__file__).resolve().with_name('region_lookup64.h').read_bytes())
        access=site_header64(runtime,epoch=region_epoch,hoist=region_hoist,fast=bool(getattr(args,'region_fast',False)));(src/'region_site_access64.h').write_text(access)
        if region_epoch:(src/'region_epoch64.h').write_bytes(Path(__file__).resolve().with_name('region_epoch64.h').read_bytes())
        region_site_report.update(header_sha256=digest(companion.read_bytes()),
            access_header_sha256=digest(access.encode()),cached_tls_sha256=digest(cached_header.encode()))
    if managed:
        from managed_identity_recipe64 import module64 as managed_module64
        original_src=src
        src=out/'managed-src';src.mkdir(exist_ok=True)
        for path in sorted(original_src.iterdir()):
            if not path.is_file():continue
            target=src/path.name
            if path.name.startswith('body_') and path.suffix=='.c':
                target.write_text(managed_module64(path.read_text()))
            else:
                target.write_bytes(path.read_bytes())
        from managed_identity_recipe64 import header_bytes64, hwmem_mode64
        header=header_bytes64(Path(__file__).resolve().parent,hwmem_mode64(args))
        (src/'managed_identity64.h').write_bytes(header)
        managed_report['header_sha256']=digest(header);managed_report['hwmem']=hwmem_mode64(args)
    cc = shlex.split(args.cc)
    compiler = compiler_identity(cc)
    android_profile = getattr(args, 'android_build_profile', 'default')
    android_flags = android_build_flags64(android_profile)
    if android_flags and not compiler['target'].startswith('aarch64'):
        raise ValueError('Android CPU build profile requires AArch64 compiler')
    flags = uniform_flags(args.opt) + args.cflag + android_flags
    if region_sites and '-DSE64_REGION_INDEX=1' not in flags:flags.append('-DSE64_REGION_INDEX=1')
    if region_epoch and '-DSE64_REGION_EPOCH64=1' not in flags:flags.append('-DSE64_REGION_EPOCH64=1')
    if region_persist and '-DSE64_REGION_PERSIST64=1' not in flags:flags.append('-DSE64_REGION_PERSIST64=1')
    if getattr(args,'region_fast',False) and '-DSE64_REGION_FAST64=1' not in flags:flags.append('-DSE64_REGION_FAST64=1')
    profile = getattr(args, 'profile', 'uniform')
    pgo = profile == 'arm64-pgo'
    hot_units = profile == 'arm64-hot-units'
    if getattr(args,'unit_inline',None) and not hot_units:
        raise ValueError('--unit-inline requires --profile arm64-hot-units')
    pgo_config = None
    if pgo or hot_units:
        from arm64_pgo64 import DEFAULT_PROFILE
        pgo_path = Path(getattr(args, 'pgo_targets', None) or DEFAULT_PROFILE)
        pgo_config = json.loads(pgo_path.read_text())
        if (pgo_config.get('profile') != profile
                or pgo_config.get('manifest_sha256') != digest((bundle/'manifest.json').read_bytes())):
            raise ValueError('PGO profile / manifest identity mismatch')
        if not getattr(args, 'group_report', None):
            raise ValueError('arm64-pgo requires --group-report')
        if getattr(args, 'hot_targets', None) or getattr(args, 'cold_opt', None):
            raise ValueError('arm64-pgo retains pinned cold groups; no hot/cold overrides')
    elif getattr(args, 'pgo_targets', None) or getattr(args, 'group_report', None):
        raise ValueError('PGO options require --profile arm64-pgo')
    compact=bool(getattr(args,'compact_boundaries',True))
    compact_header=Path(__file__).resolve().with_name('compact_boundary64.h')
    if compact:
        if not compact_header.is_file():raise FileNotFoundError('compact boundary companion missing; stage compiler headers or use --no-compact-boundaries')
        # The companion must precede any caller-supplied forced runtime include.
        flags=['-include',str(compact_header)]+flags
    hot_path = getattr(args, 'hot_targets', None)
    cold_opt = getattr(args, 'cold_opt', None)
    if bool(hot_path) != bool(cold_opt):
        raise ValueError('--hot-targets and --cold-opt must be supplied together')
    hot = set()
    if hot_path:
        from bundle_layout64 import read_profile
        hot_order = read_profile(hot_path, {int(e['target'], 16) for e in entries})
        hot = set(hot_order)
    if hot_units:
        from bundle_layout64 import read_profile
        hot_order = read_profile(pgo_path, {int(e['target'], 16) for e in entries})
    if pgo:
        from bundle_layout64 import read_profile
        hot_order = read_profile(pgo_path, {int(e['target'], 16) for e in entries})
        hot = set(hot_order)
    order_path = getattr(args, 'order_targets', None)
    if order_path:
        from bundle_layout64 import read_profile
        requested_order = read_profile(order_path, {int(e['target'], 16) for e in entries})
        if pgo or hot_units:
            from arm64_pgo64 import priority_order
            hot_order = priority_order(hot_order, requested_order)
        else:
            hot_order = requested_order
    if getattr(args, 'symbol_order', False) and not (hot_path or pgo or hot_units):
        raise ValueError('--symbol-order requires a pinned hot-target profile')
    if getattr(args, 'symbol_order', False):
        flags += ['-ffunction-sections']
    # Extra flags must not override the declared uniform semantics/profile.
    for flag in args.cflag:
        if flag.startswith(('-O', '-ffast-math', '-Ofast', '-ffp-contract=', '-funsafe-math')):
            raise ValueError('profile override is forbidden: ' + flag)
    includes = ['-I' + str(src)] + ['-I' + str(Path(p).resolve()) for p in args.include]
    baseline_path = getattr(args, 'group_manifest', None)
    baseline_bytes = Path(baseline_path).read_bytes() if baseline_path else None
    baseline = json.loads(baseline_bytes)['entries'] if baseline_bytes else None
    policies = None
    if pgo or hot_units:
        from arm64_pgo64 import pinned_groups
        pinned_bytes = Path(args.group_report).read_bytes()
        pinned = json.loads(pinned_bytes)
        if (pinned.get('manifest_sha256') != digest((bundle/'manifest.json').read_bytes())
                or pinned.get('runtime_sha256') != manifest['runtime_sha256']):
            raise ValueError('baseline group report / manifest identity mismatch')
        if hot_units:
            from hot_units64 import pinned_groups as pinned_units, validate_invocation_flags, unit_inline_exclusions
            validate_invocation_flags(flags, pinned['flags'])
            if pgo_config.get('baseline_report_sha256') != digest(pinned_bytes):
                raise ValueError('hot-unit baseline report hash mismatch')
            groups, policies = pinned_units(src, entries, pinned, out/'groups', set(pgo_config['units']))
            excluded_units = unit_inline_exclusions(args.unit_inline_exclude, policies,
                                                    getattr(args, 'unit_inline', None)) if getattr(args, 'unit_inline_exclude', None) else frozenset()
        else:
            groups, policies = pinned_groups(src, entries, pinned, out/'groups', hot)
    else:
        groups = groups_for(src, entries, args.group_bodies, args.group_bytes, out / 'groups', baseline)
    report = {'format': 1, 'complete': False, 'optimization': '-O' + args.opt,
              'local_function_binding':local_function_profile64(getattr(args,'bind_local_functions',False)),
              'compact_boundaries':{'enabled':compact,'default':True,'header_sha256':digest(compact_header.read_bytes()) if compact else None},
              'managed_identity':managed_report,
              'region_sites':region_site_report,
              'flags': flags, 'compiler': compiler, 'jobs': args.jobs,
              'manifest_sha256': digest((bundle / 'manifest.json').read_bytes()),
              'runtime_sha256': manifest['runtime_sha256'], 'bodies': len(entries),
              'groups': len(groups) - 1, 'baseline_group_bodies': args.group_bodies,
              'partition_policy': 'pin x87 baseline groups; split only non-x87 groups by source bytes',
              'group_manifest_sha256': digest(baseline_bytes) if baseline_bytes else None,
              'hot_profile_sha256': digest(Path(hot_path).read_bytes()) if hot_path else None,
              'order_profile_sha256': digest(Path(order_path).read_bytes()) if order_path else None,
              'hot_targets': len(hot), 'cold_optimization': '-O' + cold_opt if cold_opt else None,
              'symbol_order': bool(getattr(args, 'symbol_order', False)),
              'objects': [], 'errors': []}
    if pgo:
        report.update(profile=profile, pgo_profile_sha256=digest(pgo_path.read_bytes()),
                      group_report_sha256=digest(pinned_bytes),
                      partition_policy='pinned baseline cold groups; individual hot TUs; intact x87 groups',
                      pgo_boundary_source_limit=pgo_config['boundary_source_limit'])
    if hot_units:
        report.update(profile=profile, hot_units_profile_sha256=digest(pgo_path.read_bytes()),
                      group_report_sha256=digest(pinned_bytes),
                      partition_policy='exact authenticated baseline units; selected units O2',
                      selected_units=pgo_config['units'])
        if getattr(args, 'unit_inline', None):
            report['unit_inline'] = {
                'mode': args.unit_inline,
                'exclude_profile_sha256': digest(Path(args.unit_inline_exclude).read_bytes()) if getattr(args, 'unit_inline_exclude', None) else None,
                'excluded_units': sorted(excluded_units),
                'inlined_hot_units': len([n for n, p in policies.items() if p['hot'] and n not in excluded_units
                                          and '-fno-inline-functions' in p['baseline_flags']]),
                'outlined_hot_units': len([n for n, p in policies.items() if p['hot'] and n in excluded_units])}
    if android_flags:
        report['android_build_profile'] = {'profile':android_profile, 'flags':android_flags, 'default':False}
    report_path = out / 'compile-report.json'
    atomic_json(report_path, report)
    deadline = started + args.deadline
    cancelled = threading.Event()
    def remaining():
        seconds = min(args.timeout, deadline - time.monotonic())
        if seconds <= 0 or cancelled.is_set():
            raise TimeoutError('build deadline / cancellation')
        return seconds
    def compile_one(group):
        path, targets, source_bytes = group
        t = time.monotonic()
        # Keep historical x87 TU groups intact: one hot member makes the entire
        # group hot. The table always uses the primary optimization profile.
        group_opt = args.opt if not cold_opt or not targets or hot.intersection(targets) else cold_opt
        group_flags = [('-O' + group_opt) if f == '-O' + args.opt else f for f in flags]
        if pgo:
            from arm64_pgo64 import group_flags as pgo_flags
            policy = policies[path.name]
            group_flags = pgo_flags(flags, policy, pgo_config['boundary_source_limit'])
            group_opt = policy['optimization'][2:]
        if hot_units:
            from hot_units64 import group_flags as unit_flags
            policy = policies[path.name]
            group_flags = unit_flags(flags, policy, getattr(args,'unit_inline',None), excluded_units)
            group_opt = policy['optimization'][2:]
        # Preprocess every candidate, even cache hits. This is deliberate: an
        # include scanner cannot correctly fingerprint conditional/system includes.
        with tempfile.TemporaryDirectory(prefix='se64-compile-') as tmpdir:
            pp, obj = Path(tmpdir) / 'body.i', Path(tmpdir) / 'body.o'
            subprocess.run(cc + group_flags + includes + ['-E', '-P', str(path), '-o', str(pp)],
                           check=True, capture_output=True, timeout=remaining())
            key = cache_key(pp.read_bytes(), group_flags, compiler)
            cached, receipt = cache / (key + '.o'), cache / (key + '.json')
            reused = False
            if cached.is_file() and receipt.is_file():
                meta = json.loads(receipt.read_text())
                reused = meta.get('key') == key and meta.get('object_sha256') == digest(cached.read_bytes())
            if not reused:
                compile_cmd = cc + group_flags + ['-x', 'cpp-output', '-c', str(pp), '-o', str(obj)]
                for attempt in range(2):
                    try:
                        subprocess.run(compile_cmd, check=True, capture_output=True, timeout=remaining())
                        break
                    except subprocess.CalledProcessError as err:
                        err_text = (err.stderr or b'').decode(errors='replace') if isinstance(err.stderr, bytes) else (err.stderr or '')
                        is_signal_crash = (
                            err.returncode < 0
                            or err.returncode >= 128
                            or 'clang frontend command failed with exit code 13' in err_text
                        )
                        if attempt == 0 and is_signal_crash and not cancelled.is_set():
                            time.sleep(2.0)
                            continue
                        raise
                object_sha = digest(obj.read_bytes())
                # Per-key atomic promotion; two concurrent identical compilations
                # may race, but a receipt never authenticates different bytes.
                with tempfile.NamedTemporaryFile(dir=cache, delete=False) as f:
                    promoted = Path(f.name)
                try:
                    shutil.copyfile(obj, promoted)
                    os.replace(promoted, cached)
                finally:
                    promoted.unlink(missing_ok=True)
                atomic_json(receipt, {'key': key, 'object_sha256': object_sha,
                                     'flags': group_flags, 'compiler': compiler})
            else:
                object_sha = meta['object_sha256']
            return {'source': path.name, 'targets': [hex(t) for t in targets],
                    **({'pgo':policies[path.name]} if pgo else {}),
                    **({'hot_unit':policies[path.name]['hot']} if hot_units else {}),
                    'source_bytes': source_bytes, 'optimization': '-O' + group_opt, 'flags': group_flags, 'key': key, 'path': str(cached),
                    'object_sha256': object_sha, 'bytes': cached.stat().st_size,
                    'cache_hit': reused, 'seconds': round(time.monotonic() - t, 3)}
    failed = False
    last_checkpoint = time.monotonic()
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        queue = iter(sorted(groups, key=lambda group: group[2], reverse=True))
        pending = {}
        def submit():
            group = next(queue, None)
            if group is not None:
                pending[pool.submit(compile_one, group)] = group[0].name
        for _ in range(args.jobs):
            submit()
        while pending:
            done, _ = wait(pending, return_when=FIRST_COMPLETED)
            for future in done:
                name = pending.pop(future)
                try:
                    report['objects'].append(future.result())
                except Exception as error:
                    failed = True
                    cancelled.set()
                    stderr = getattr(error, 'stderr', b'') or b''
                    if isinstance(stderr, bytes):
                        stderr = stderr.decode(errors='replace')
                    report['errors'].append({'source': name, 'error': str(error), 'stderr': stderr[-4000:]})
                if not failed:
                    submit()
            report['seconds'] = round(time.monotonic() - started, 3)
            n = len(report['objects'])
            if time.monotonic() - last_checkpoint >= 10 or failed or not pending:
                atomic_json(report_path, report)
                print('compiled %d/%d in %.1fs' % (n, len(groups), report['seconds']), flush=True)
                last_checkpoint = time.monotonic()
    if failed:
        import sys
        for err in report['errors'][:5]:
            print(f"COMPILE_ERROR [{err.get('source', '?')}]: {err.get('error', '')}", file=sys.stderr, flush=True)
            if err.get('stderr'):
                print(err['stderr'][-2000:], file=sys.stderr, flush=True)
        raise RuntimeError('uniform build incomplete; see ' + str(report_path))
    by_source = {o['source']: o for o in report['objects']}
    objects = [by_source[path.name]['path'] for path, _, _ in groups]
    rsp = out / 'link.rsp'
    rsp.write_text('\n'.join(shlex.quote(p) for p in objects) + '\n')
    # x87 calls use the matching PIC Berkeley archive. SSE scalar execution is
    # supplied by the driver export ABI (se_fp_scalar and se_fp_sqrt64).
    x87 = (src / 'x87_64.h').is_file()
    link = []
    if x87:
        if not args.softfloat:
            raise ValueError('x87 bundle requires --softfloat PIC archive')
        link = [str(Path(args.softfloat).resolve()), '-Wl,--exclude-libs,ALL']
    if getattr(args, 'symbol_order', False):
        from bundle_layout64 import order_symbols
        order = out / 'symbol-order.txt'
        order.write_text(''.join(n + '\n' for n in order_symbols(hot_order)))
        # LLD only. A different linker must fail rather than silently ignore it.
        link += ['-Wl,--symbol-ordering-file=' + str(order), '-Wl,--no-warn-symbol-ordering']
        report['symbol_order_sha256'] = digest(order.read_bytes())
    output = out / args.library
    temporary = output.with_suffix(output.suffix + '.pending')
    command = cc + ['-shared', '-o', str(temporary), '@' + str(rsp)] + link + local_function_flags64(getattr(args,'bind_local_functions',False)) + args.ldflag + ['-lm', '-ldl']
    t = time.monotonic()
    report['link_command'] = command
    report['softfloat_sha256'] = digest(Path(args.softfloat).read_bytes()) if x87 else None
    try:
        subprocess.run(command, check=True, capture_output=True, timeout=remaining())
        report['tls_gate'] = require_dynamic_tls(temporary)
    except Exception as error:
        stderr = getattr(error, 'stderr', b'') or b''
        if isinstance(stderr, bytes):
            stderr = stderr.decode(errors='replace')
        report['errors'].append({'phase': 'link', 'error': str(error), 'stderr': stderr[-4000:]})
        report['seconds'] = round(time.monotonic() - started, 3)
        atomic_json(report_path, report)
        raise RuntimeError('uniform link failed: ' + (stderr[-2000:] or str(error))) from error
    os.replace(temporary, output)
    report.update(complete=True, seconds=round(time.monotonic() - started, 3),
                  link_seconds=round(time.monotonic() - t, 3),
                  library=str(output), library_bytes=output.stat().st_size,
                  library_sha256=digest(output.read_bytes()),
                  cache_hits=sum(o['cache_hit'] for o in report['objects']))
    atomic_json(report_path, report)
    print(json.dumps({k: v for k, v in report.items() if k not in ('compiler', 'objects')}, indent=2))
    return report


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--bundle', required=True)
    p.add_argument('--output', required=True)
    p.add_argument('--cache', required=True)
    p.add_argument('--cc', default='gcc')
    p.add_argument('--android-build-profile', choices=('default','sd8gen1'), default='default', help='opt-in declared Android CPU target; retains TLS, optimization partitions and FP rules')
    p.add_argument('--opt', choices=('0', '1', '2', 's', 'z'), default='1')
    p.add_argument('--profile', choices=('uniform','arm64-pgo','arm64-hot-units'), default='uniform', help='opt-in sample-guided O2 hot bodies with pinned O1/Oz cold groups')
    p.add_argument('--pgo-targets', help='pinned sampled profile (default arm64-pgo-input44.json)')
    p.add_argument('--group-report', help='authenticated baseline report or explicit partition-only plan whose memberships/optimizations must be retained; new objects are always independently checked')
    p.add_argument('--unit-inline-exclude',help='explicit JSON profile ({format:1,units:[...]}) of sampled-hot compile units that keep -fno-inline-functions although --unit-inline is active; build-cost exception only, recorded in the report')
    p.add_argument('--unit-inline',choices=('hot','all'),help='CODEGEN12, with --profile arm64-hot-units: drop -fno-inline-functions for the selected hot (O2) units only (hot) or for every unit incl. the cold -Oz ones (all: ~21%% smaller cold text); semantics unchanged')
    p.add_argument('--hot-targets', help='pinned JSON profile of ordered manifest roots; does not imply execution coverage')
    p.add_argument('--order-targets', help='separate ordered root profile for layout, without changing optimization membership')
    p.add_argument('--cold-opt', choices=('s', 'z'), help='size optimization for cold historical groups; hot/table retain --opt')
    p.add_argument('--symbol-order', action='store_true', help='function sections + LLD symbol ordering for the hot profile')
    p.add_argument('--jobs', type=int, default=4)
    p.add_argument('--group-manifest', help='pin historical body group membership; append new roots in separate groups')
    p.add_argument('--group-bodies', type=int, default=32)
    p.add_argument('--group-bytes', type=int, default=1024*1024)
    p.add_argument('--timeout', type=float, default=240)
    p.add_argument('--deadline', type=float, default=2400)
    p.add_argument('--include', action='append', default=[])
    p.add_argument('--managed-identity',action='store_true',help='derive compact managed scalar bodies in owned output, preserving input source/manifest hashes')
    p.add_argument('--hwmem-inline',dest='hwmem_inline',action='store_true',help='like --hwmem but inline asm-goto sites with a fault table (se_hw_ex section); implies --hwmem and --managed-identity')
    p.add_argument('--hwmem',action='store_true',help='hardware-checked scalar profile (docs/SE64-HWMEM.md); implies --managed-identity; matching driver must arm it (SE64_HWMEM=1)')
    p.add_argument('--region-sites',action='store_true',help='derive cached TLS and address-base checked descriptor indices in owned output; matching REGION_INDEX driver required; input source/manifest unchanged')
    p.add_argument('--region-persist',action='store_true',help='opt-in per-thread persistent epoch windows (implies --region-epoch); driver compile flag -DSE64_REGION_PERSIST64 is added to the bundle flags')
    p.add_argument('--region-hoist',action='store_true',help='opt-in loop-level group arming of epoch windows (implies --region-epoch); matching driver required')
    p.add_argument('--region-fast',action='store_true',help='opt-in fast window front end for scalar 1/2/4/8-byte loads/stores (implies --region-epoch); exact path unchanged on every miss')
    p.add_argument('--region-epoch',action='store_true',help='derive cached TLS and epoch-validated memory windows in owned output (implies --region-sites); matching driver with epoch bumps required')
    p.add_argument('--compact-boundaries',action=argparse.BooleanOptionalAction,default=True,help='share complete instruction boundaries (default); --no-compact-boundaries restores the pinned expanded runtime')
    p.add_argument('--cflag', action='append', default=[])
    p.add_argument('--bind-local-functions', action='store_true', help='opt-in bundle-owned function binding; keep exports, runtime imports and weak TLS data unchanged')
    p.add_argument('--ldflag', action='append', default=[])
    p.add_argument('--softfloat')
    p.add_argument('--library', default='libse64bodybundle.so')
    args = p.parse_args()
    if getattr(args,'hwmem_inline',False):args.hwmem=True
    if getattr(args,'hwmem',False):args.managed_identity=True
    if min(args.jobs, args.group_bodies, args.group_bytes, args.timeout, args.deadline) <= 0:
        p.error('jobs, grouping and time bounds must be positive')
    build(args)


if __name__ == '__main__':
    main()
