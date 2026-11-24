#!/usr/bin/env python3
"""Whole-image AOT body bundle pipeline (private; no generated code in git).

Lifts EVERY .pdata function of the pinned private main image plus every target
observed in the coordinator's asset-local body manifests, using the exact
bounds/budget rules of body_coordinator.compile(), then compiles the surviving
bodies into HOST and arm64 bundle shared objects through the pinned build
container.

Incremental: each body is a content-addressed src/body_<target>.c file; bodies
are compiled through unity groups whose file name embeds the content hash of
(runtime+ABI headers, member body hashes), and object directories embed the
compiler/flags hash -- unchanged bodies are never relifted or recompiled.
"""
from __future__ import annotations
from tls_dlopen64 import require_dynamic_tls
from bundle_binding64 import local_function_profile64
import argparse, bisect, hashlib, json, multiprocessing, os, re, shlex, subprocess, sys, time
from pathlib import Path
from cached_tls64 import cached_tls_header64, configure_cached_tls_module64

MAIN_SHA = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'

def sha(data: bytes) -> str: return hashlib.sha256(data).hexdigest()

def write_if_changed(path: Path, data: bytes):
    if not path.is_file() or path.read_bytes() != data:
        tmp = path.with_name(path.name + '.part.%d' % os.getpid())
        tmp.write_bytes(data)
        os.replace(tmp, path)

def bind_direct_calls(module: str, roots: set[int]) -> tuple[str, int]:
    """Rewrite static calls/tails whose exact entry is part of this bundle."""
    call_re = re.compile(r'se_call_static\(c,UINT64_C\(0x([0-9a-fA-F]+)\),UINT64_C\(0x([0-9a-fA-F]+)\)\)')
    tail_re = re.compile(r'se_tail_static\(c,UINT64_C\(0x([0-9a-fA-F]+)\)\)')
    callees = set()
    direct_count = [0]
    def replace(match):
        target = int(match.group(1), 16)
        if target not in roots:
            return match.group(0)
        direct_count[0] += 1
        callees.add(target)
        return (f'se_call_entry(c,UINT64_C(0x{target:x}),'
                f'UINT64_C(0x{int(match.group(2),16):x}),'
                f'se_body_entry_body_{target:016x})')
    updated, _ = call_re.subn(replace, module)
    def replace_tail(match):
        target = int(match.group(1), 16)
        if target not in roots:
            return match.group(0)
        direct_count[0] += 1
        callees.add(target)
        return f'se_tail_entry(c,UINT64_C(0x{target:x}),se_body_entry_body_{target:016x})'
    updated, _ = tail_re.subn(replace_tail, updated)
    if callees:
        declarations = ''.join(f'extern int se_body_entry_body_{t:016x}(SeCpu*);\n'
                               for t in sorted(callees))
        marker = '#include "body_abi64.h"\n'
        if marker not in updated:
            raise ValueError('body module has no expected ABI include')
        updated = updated.replace(marker, marker + declarations, 1)
    return updated, direct_count[0]

def reason_key(exc: BaseException) -> str:
    msg = re.sub(r'0x[0-9a-f]+', '0xX', str(exc))
    msg = re.sub(r'\d+', 'N', msg)[:80]
    return type(exc).__name__ + ': ' + msg

# ---- globals shared with fork() lift workers ----
G = {}

def lift_one(target: int):
    """Lift one target with the coordinator's exact bounds/budget rules."""
    image_sha = None
    for sha_, spec in G['specs'].items():
        if any(lo <= target < hi for lo, hi in spec['executable_ranges']):
            image_sha = sha_
            break
    if image_sha is None:
        image_sha = MAIN_SHA
    image = G['images'][image_sha]
    row = {'target': target, 'image_sha256': image_sha}
    try:
        if not image.executable(target):
            raise ValueError('target not executable in pinned image')
        ends, starts = G['unwind'][image_sha]
        jumps = None
        if image_sha == MAIN_SHA:
            jumps = G['jumps'].get(target)
        span = max(0, ends.get(target, target) - target)
        local_end = ends.get(target)
        if jumps and target == 0x1410c5600:
            local_end = 0x1410c5807
            span = local_end - target
        if jumps and not span:
            raise ValueError('bounded local jump range')
        bound = local_end if jumps else None
        if target not in ends and not jumps:
            k = bisect.bisect_right(starts, target)
            inside = k > 0 and ends[starts[k - 1]] > target
            if not inside and k < len(starts):
                bound = starts[k]
        from lift import Function, Unsupported, body_limits_for_span
        instruction_budget, span_limit = body_limits_for_span(span)
        def _function(bound_arg, case_map):
            return Function(image, target, bound_arg,
                max_instructions=instruction_budget,
                max_span=span_limit, allow_calls=True, allow_tail=True,
                allow_indirect_calls=True, allow_untranslated=True, local_indirect_targets=case_map)
        try:
            function = _function(bound, jumps)
        except Unsupported:
            if not jumps:
                raise
            # se64-glm-sky jump-table fallback (ladder step 2 of the verified
            # whole-image bundle, agent/se64-glm-bundlefast lift_target): a jump
            # table whose case blocks leave the first .pdata fragment of a split
            # function cannot be bounded by that fragment's end; keep the table
            # jump dispatched dynamically via se_tail with no local case map.
            bound = None
            if target not in ends:
                k = bisect.bisect_right(starts, target)
                inside = k > 0 and ends[starts[k - 1]] > target
                if not inside and k < len(starts):
                    bound = starts[k]
            function = _function(bound, None)
        body = function.emit(block_safepoint=G.get('block_safepoint',False))
        canonical_sha = sha(body.encode())
        if G.get('register_spans',False):
            body = function.emit(block_safepoint=G.get('block_safepoint',False),register_spans=True)
        if G.get('block_play',False):
            body = function.emit(block_play=G['block_play'], play_lean=G.get('play_lean',False))
        if G.get('block_locals',False):
            body = function.emit(block_locals=G['block_locals'])
        import lift as _lift
        extras = [h for h, markers in sorted(_lift.EXTENSION_HEADERS.items())
                  if any(m in body for m in markers)]
        name = f'body_{target:016x}'
        module = ('#include "body_abi64.h"\n' + ''.join(f'#include "{h}"\n' for h in extras)
                  + '\n' + body + '\n'
                  f'static const SeBodyAbi64 abi_{name}=SE_BODY_ABI_INIT64(UINT64_C(0x{target:x}),"{image_sha}","{G["runtime_sha"]}","{canonical_sha}");\n'
                  f'const SeBodyAbi64 *se_body_abi_{name}(void){{return &abi_{name};}}\n'
                  f'int se_body_entry_{name}(SeCpu*c){{return {function.name}(c);}}\n')
        data = module.encode()
        write_if_changed(G['srcdir'] / (name + '.c'), data)
        row.update(status='ok', source_sha256=canonical_sha, extras=extras,
                   instructions=len(function.instructions),
                   unsupported_sites=len(function.untranslated), bytes=len(data))
    except BaseException as e:  # categorized, never silent
        row.update(status='fail', reason=reason_key(e), detail=(type(e).__name__ + ': ' + str(e))[:300])
    return row

def collect_targets(args, images, specs, cache: Path):
    """All .pdata functions of the main image plus every manifest target.

    The 271 asset-local manifests hold ~392k rows; parsing them takes minutes,
    so the compact target set is cached keyed by (path,size,mtime) of every
    input manifest."""
    main = images[MAIN_SHA]
    targets = {t: MAIN_SHA for t in {a for a, _, _ in main.unwind_ranges()}}
    import glob as _glob
    paths = [p for pattern in args.manifests for p in sorted(_glob.glob(pattern))]
    cache_key = sha(json.dumps([[str(p), p.stat().st_size, p.stat().st_mtime_ns]
                                for p in paths]).encode())
    manifest_rows, manifest_targets = 0, set()
    if cache.is_file():
        try:
            prior = json.loads(cache.read_text())
            if prior.get('key') == cache_key:
                manifest_rows, manifest_targets = prior['rows'], {int(t) for t in prior['targets']}
        except Exception:
            manifest_rows, manifest_targets = 0, set()
    if not manifest_targets and paths:
        for path in paths:
            events = json.loads(Path(path).read_text())
            setup = next((e for e in events if e.get('phase') == 'setup'), None)
            if not setup or setup.get('image_sha256') != MAIN_SHA:
                raise ValueError(f'{path}: unexpected or missing pinned main image')
            for e in events:
                if e.get('phase') != 'compiled_NOT_execution':
                    continue
                m = re.fullmatch(r'([0-9a-f]{16})-([0-9a-f]{16})', e.get('request', ''))
                if not m:
                    raise ValueError(f'{path}: malformed request {e.get("request")!r}')
                manifest_rows += 1
                manifest_targets.add(int(m.group(2), 16))
        cache.write_text(json.dumps({'key': cache_key, 'rows': manifest_rows,
            'targets': sorted(manifest_targets)}))
    for t in manifest_targets:
        targets[t] = None
    for t in list(targets):
        if targets[t] is None:
            for sha_, spec in specs.items():
                if any(lo <= t < hi for lo, hi in spec['executable_ranges']):
                    targets[t] = sha_
                    break
            else:
                targets[t] = MAIN_SHA
    return targets, manifest_rows

def build(args):
    from region_sites64 import validate_options64, header64 as region_site_header64, module64 as region_site_module64
    region_sites=validate_options64(args)
    root = Path(__file__).resolve().parent
    sys.path.insert(0, str(root))
    t0 = time.monotonic()
    from pe64 import Image
    from redist64 import REDIST

    dest = Path(args.output).resolve()
    dest.mkdir(parents=True, exist_ok=True)
    srcdir = dest / 'src'
    srcdir.mkdir(exist_ok=True)

    main = Image(args.image)
    if main.sha256 != MAIN_SHA:
        raise ValueError('main PE pin mismatch')
    images = {MAIN_SHA: main}
    specs = {}
    for spec in REDIST:
        im = Image(spec['private_path'])
        if im.sha256 != spec['sha256'] or im.base != spec['image_base']:
            raise ValueError('redistributable pin mismatch: ' + spec['name'])
        images[im.sha256] = im
        specs[im.sha256] = spec
    G['images'] = images
    G['specs'] = specs
    G['unwind'] = {}
    for digest, im in images.items():
        ends = {a: b for a, b, _ in im.unwind_ranges()}
        G['unwind'][digest] = (ends, sorted(ends))
    cfg = Path(args.local_indirect_targets)
    data = json.loads(cfg.read_text())
    assert data['original_image_sha256'] == MAIN_SHA
    G['jumps'] = {int(a, 16): {int(pc, 16): [int(x, 16) for x in ts] for pc, ts in js.items()}
                  for a, js in data.get('functions', {}).items()}
    rh = (root / 'runtime.h').read_bytes()
    ah = (root / 'body_abi64.h').read_bytes()
    G['runtime_sha'] = sha(rh)
    G['srcdir'] = srcdir
    G['block_safepoint'] = bool(getattr(args,'block_observer_guard',False) or getattr(args,'inline_safepoint',False))
    G['register_spans'] = bool(getattr(args,'register_spans',False))
    G['block_play'] = (max(1,int(getattr(args,'block_play_min',1))) if getattr(args,'block_play',False) else False)
    if G['block_play'] and (G['register_spans'] or G['block_safepoint']):
        raise ValueError('--block-play excludes --register-spans/--block-observer-guard/--inline-safepoint')
    G['play_lean'] = bool(getattr(args,'play_lean',False))
    if G['play_lean'] and not G['block_play']:
        raise ValueError('--play-lean requires --block-play')
    G['block_locals'] = (max(1,int(getattr(args,'block_locals_min',1))) if getattr(args,'block_locals',False) else False)
    if G['block_locals'] and (G['block_play'] or G['register_spans'] or G['block_safepoint']):
        raise ValueError('--block-locals excludes --block-play/--register-spans/--block-observer-guard/--inline-safepoint')
    if G['block_locals'] and any(getattr(args,n,False) for n in ('region_sites','scalar_memory','inline_alu','managed_identity')):
        raise ValueError('--block-locals is not composed with --region-sites/--scalar-memory/--inline-alu/--managed-identity')
    write_if_changed(srcdir / 'runtime.h', rh)
    write_if_changed(srcdir / 'body_abi64.h', ah)
    if getattr(args,'direct_calls',False):
        # runtime.h includes it last when SE64_DIRECT_CALLS=1 (bundle variant flags).
        write_if_changed(srcdir / 'direct_calls64.h', (root / 'direct_calls64.h').read_bytes())

    targets, manifest_rows = collect_targets(args, images, specs, dest / 'manifest-targets-cache.json')
    all_targets = sorted(targets)
    if args.limit:
        stride = max(1, len(all_targets) // args.limit)
        all_targets = all_targets[::stride][:args.limit]
    report = {'pipeline': 'aot_bundle64', 'main_image_sha256': MAIN_SHA,
              'register_spans': {'enabled':G['register_spans'],'default':False,
                                 'scheduler_fastpath_requires_matching_driver_inline_safepoint':True},
              'block_locals': {'enabled':bool(G['block_locals']),'default':False,'min_block':int(G['block_locals']) if G['block_locals'] else None},
              'block_play': {'enabled':bool(G['block_play']),'default':False,'min_block':int(G['block_play']) if G['block_play'] else None},
              'play_lean': {'enabled':bool(G['play_lean']),'default':False,'requires':['block_play'],'slow_arm':'se_play_legacy64',
                            'header_sha256': sha((root/'play_lean64.h').read_bytes()) if G['play_lean'] else None},
              'runtime_sha256': G['runtime_sha'],
              'block_observer_guard': {'compiled': bool(getattr(args, 'block_observer_guard', False)), 'runtime_key': 'SE64_BLOCK_OBSERVER_GUARD', 'default': 0},
              'inline_safepoint': {'enabled': bool(getattr(args, 'inline_safepoint', False) or getattr(args,'block_observer_guard',False)),
                                   'requires_matching_driver_define': True},
              'pdata_functions_main': len({a for a, _, _ in main.unwind_ranges()}),
              'manifest_compiled_rows': manifest_rows,
              'selected_targets': len(all_targets)}

    # lifter identity: relift only when the lifter inputs change
    inputs = [b'aot-v1-coordinator-bounds', b'block-safepoint=' + str(int(G['block_safepoint'])).encode()]
    if G['register_spans']:
        inputs += [b'register-spans=1',sha((root/'register_span64.py').read_bytes()).encode(),
                   sha((root/'register_span64.h').read_bytes()).encode(),
                   sha((root/'execution_state64.h').read_bytes()).encode()]
    if G['block_play']:
        inputs += [b'block-play=' + str(G['block_play']).encode(), sha((root/'block_play64.h').read_bytes()).encode()]
    if G['play_lean']:
        inputs += [b'play-lean=1', sha((root/'play_lean64.h').read_bytes()).encode()]
    if G['block_locals']:
        inputs += [b'block-locals=' + str(G['block_locals']).encode(), sha((root/'block_locals64.h').read_bytes()).encode(),
                   sha((root/'block_locals64.py').read_bytes()).encode(), sha((root/'block_play64.h').read_bytes()).encode()]
    for n in sorted(os.listdir(root)):
        if (n.startswith('lift') and n.endswith(('.py', '.h'))) or n.endswith('_ext.h') \
           or n in ('pe64.py', 'redist64.py', 'runtime.h', 'body_abi64.h', 'block_observer64.h'):
            inputs += [n.encode(), sha((root / n).read_bytes()).encode()]
    inputs += [json.dumps(sorted(targets.items())).encode()]
    lifter_hash = sha(b'\0'.join(inputs))
    index_path = dest / 'index.json'
    index = {}
    if index_path.is_file():
        try:
            prior = json.loads(index_path.read_text())
            if prior.get('lifter_hash') == lifter_hash:
                index = prior.get('entries', {})
        except Exception:
            index = {}
    def fresh(t):
        key = f'{t:016x}'
        return key not in index or not (srcdir / f'body_{key}.c').is_file() \
            or not index.get(key, {}).get('source_sha256')
    reuse = 0
    pending = []
    for t in all_targets:
        if fresh(t):
            pending.append(t)
        else:
            reuse += 1

    rows = []
    lift_seconds = 0.0
    if pending:
        tl = time.monotonic()
        if args.jobs > 1:
            ctx = multiprocessing.get_context('fork')
            with ctx.Pool(args.jobs) as pool:
                rows = pool.map(lift_one, pending, chunksize=max(1, len(pending) // (args.jobs * 8)))
        else:
            rows = [lift_one(t) for t in pending]
        lift_seconds = time.monotonic() - tl
    for t in all_targets:
        key = f'{t:016x}'
        if key in index and key not in {f'{r["target"]:016x}' for r in rows}:
            e = index[key]
            rows.append({'target': t, 'image_sha256': e['image_sha256'], 'status': 'ok',
                         'source_sha256': e['source_sha256'], 'extras': e['extras'],
                         'instructions': e.get('instructions'),
                         'unsupported_sites': e.get('unsupported_sites', 0)})
    ok = sorted([r for r in rows if r['status'] == 'ok'], key=lambda r: r['target'])
    failed = [r for r in rows if r['status'] == 'fail']
    reasons = {}
    for r in failed:
        reasons.setdefault(r['reason'], []).append(r['target'])
    # publish extension headers used by emitted bodies
    extras_used = sorted({h for r in ok for h in r['extras']})
    if G['block_locals']:
        # block_locals64.h includes block_play64.h (the shared mode/enter declaration header);
        # the marker scan sees only block_locals64.h, so stage the dependency explicitly.
        extras_used = sorted(set(extras_used) | {'block_play64.h'})
    for h in extras_used:
        write_if_changed(srcdir / h, (root / h).read_bytes())
    # Bind immediate CALLs to exact bundle roots. The canonical lifted body
    # digest and ABI stay JIT-compatible; this deterministic rewrite changes
    # only bundle code generation.
    roots = {r['target'] for r in ok}
    direct_sites = 0
    indirect_site_count = 0
    scalar_sites = alu_sites = 0
    scalar_enabled = bool(getattr(args, 'scalar_memory', False))
    alu_enabled = bool(getattr(args, 'inline_alu', False))
    fp_inline_enabled = bool(getattr(args, 'fp_inline', False))
    fp_inline_sites = 0
    fp_targets = None
    if fp_inline_enabled and getattr(args, 'fp_inline_targets', None):
        from bundle_layout64 import read_profile
        fp_targets = set(read_profile(args.fp_inline_targets, {r['target'] for r in ok}))
    perf_headers = {}
    tls_enabled=bool(getattr(args,'cache_body_tls',False))
    region_site_counts={'sites':0,'slots':0,'functions':0}
    region_hoist_counts={'loops':0,'groups':0,'sites':0,'rejected_loops':0}
    # Unconfigure a cached derived body BEFORE the other reversible passes.
    # runtime.h and canonical semantic/source digests remain unmodified.
    opaque_tls=bool(getattr(args,'opaque_body_tls',False))
    memoize_tls=bool(getattr(args,'memoize_body_tls',False))
    if (opaque_tls or memoize_tls) and not tls_enabled:
        raise ValueError('--opaque-body-tls/--memoize-body-tls require --cache-body-tls')
    tls_header,tls_names=cached_tls_header64(rh.decode(),(root/'scalar_memory64.h').read_text(),opaque_addresses=opaque_tls,memoize_addresses=memoize_tls)
    if tls_enabled:
        perf_headers['region_lookup64.h']=(root/'region_lookup64.h').read_bytes()
        write_if_changed(srcdir/'region_lookup64.h',perf_headers['region_lookup64.h'])
        perf_headers['cached_tls_helpers64.h']=tls_header.encode()
        write_if_changed(srcdir/'cached_tls_helpers64.h',perf_headers['cached_tls_helpers64.h'])
    if region_sites:
        perf_headers['region_sites64.h']=(root/'region_sites64.h').read_bytes()
        perf_headers['region_site_access64.h']=region_site_header64(rh.decode(),epoch=bool(getattr(args,'region_epoch',False)),hoist=bool(getattr(args,'region_hoist',False)),fast=bool(getattr(args,'region_fast',False))).encode()
        names_=['region_sites64.h','region_site_access64.h']
        if getattr(args,'region_epoch',False):
            perf_headers['region_epoch64.h']=(root/'region_epoch64.h').read_bytes();names_.append('region_epoch64.h')
        for name in names_:
            write_if_changed(srcdir/name,perf_headers[name])
    tls_sites=0
    binding=local_function_profile64(getattr(args,'bind_local_functions',False))
    compact = bool(getattr(args,'compact_boundaries',True))
    if compact:
        for name in ('compact_boundary64.h','execution_state64.h'):
            perf_headers[name]=(root/name).read_bytes()
            write_if_changed(srcdir/name,perf_headers[name])
    report['local_function_binding']=binding
    report['compact_boundaries']={'enabled':compact,'default':True,
        'header_sha256':sha(perf_headers['compact_boundary64.h']) if compact else None}
    if G['register_spans']:
        perf_headers['register_span64.h'] = (root/'register_span64.h').read_bytes()
    if G['register_spans'] or G['block_play'] or G['block_locals'] or any(getattr(args,name,False) for name in ('fast_scheduler','inline_safepoint','block_observer_guard')):
        perf_headers['execution_state64.h'] = (root/'execution_state64.h').read_bytes()
        write_if_changed(srcdir/'execution_state64.h',perf_headers['execution_state64.h'])
    for enabled, name in ((scalar_enabled, 'scalar_memory64.h'), (alu_enabled, 'alu_inline64.h'),
                          (fp_inline_enabled, 'fp_inline64.h'), (fp_inline_enabled, 'fp_fast_core64.h')):
        if enabled:
            perf_headers[name] = (root / name).read_bytes()
            write_if_changed(srcdir / name, perf_headers[name])
    for r in ok:
        body_path = srcdir / f'body_{r["target"]:016x}.c'
        module = body_path.read_text()
        module,_=region_site_module64(module,False)
        from managed_identity_recipe64 import module64 as managed_module64
        module=managed_module64(module,False)
        module,_=configure_cached_tls_module64(module,tls_names,False)
        updated, count = bind_direct_calls(module, roots)
        direct_sites += count
        if getattr(args,'direct_calls',False):
            from direct_calls_codegen64 import configure_direct_calls_module64
            updated,direct_call_sites=configure_direct_calls_module64(updated)
            indirect_site_count += direct_call_sites
        from alu_codegen64 import configure_perf_module64
        updated, scalar_count, alu_count = configure_perf_module64(updated, scalar_enabled, alu_enabled)
        if tls_enabled:
            updated,count=configure_cached_tls_module64(updated,tls_names)
            tls_sites+=count
        if region_sites:
            updated,counts=region_site_module64(updated,epoch=bool(getattr(args,'region_epoch',False)),hoist=bool(getattr(args,'region_hoist',False)),persist=bool(getattr(args,'region_persist',False)))
            for key in('sites','slots','functions'):region_site_counts[key]+=counts[key]
            for key in region_hoist_counts:region_hoist_counts[key]+=counts.get('hoist',{}).get(key,0)
        updated=managed_module64(updated,bool(getattr(args,'managed_identity',False)))
        from fp_inline_codegen64 import configure_fp_inline_module64
        updated, fp_count = configure_fp_inline_module64(updated, fp_inline_enabled and (fp_targets is None or r['target'] in fp_targets))
        fp_inline_sites += fp_count
        scalar_sites += scalar_count
        alu_sites += alu_count
        write_if_changed(body_path, updated.encode())
    if getattr(args,'managed_identity',False):
        from managed_identity_recipe64 import header_bytes64, hwmem_mode64
        perf_headers['managed_identity64.h']=header_bytes64(root,hwmem_mode64(args))
        write_if_changed(srcdir/'managed_identity64.h',perf_headers['managed_identity64.h'])
    report['managed_identity']={'enabled':bool(getattr(args,'managed_identity',False)), 'header_sha256':sha(perf_headers['managed_identity64.h']) if getattr(args,'managed_identity',False) else None}
    report['direct_call_sites'] = direct_sites
    report['direct_indirect_sites'] = {'enabled':bool(getattr(args,'direct_calls',False)),
        'default':False,'sites':indirect_site_count,
        'runtime_define':'SE64_DIRECT_CALLS=1',
        'driver_build_option':'SE64_DIRECT_CALLS=1 (direct_calls_driver64.py)'}
    report['cached_body_tls']={'enabled':tls_enabled,'default':False,'sites':tls_sites,
        'helper_sha256':sha(tls_header.encode()) if tls_enabled else None}
    report['region_sites']={'enabled':region_sites,'default':False,'epoch':bool(getattr(args,'region_epoch',False)),'hoist':bool(getattr(args,'region_hoist',False)),'persist':bool(getattr(args,'region_persist',False)),**({'fast':True} if getattr(args,'region_fast',False) else {}),'hoisted':region_hoist_counts,**region_site_counts,
        'maximum_slots_per_function':256,'requires_matching_driver_region_index':True,
        'header_sha256':sha(perf_headers['region_sites64.h']) if region_sites else None,
        'access_header_sha256':sha(perf_headers['region_site_access64.h']) if region_sites else None}
    if opaque_tls:
        report['cached_body_tls']['opaque_addresses']=True
    if memoize_tls:
        report['cached_body_tls']['memoized_addresses']=True
    report['scalar_memory'] = {'enabled': scalar_enabled, 'sites': scalar_sites,
                              'header_sha256': sha(perf_headers['scalar_memory64.h']) if scalar_enabled else None}
    report['fp_inline'] = {'enabled': fp_inline_enabled, 'default': False, 'sites': fp_inline_sites,
                          'header_sha256': sha(perf_headers['fp_inline64.h']) if fp_inline_enabled else None,
                          'core_header_sha256': sha(perf_headers['fp_fast_core64.h']) if fp_inline_enabled else None}
    report['inline_alu'] = {'enabled': alu_enabled, 'sites': alu_sites,
                           'header_sha256': sha(perf_headers['alu_inline64.h']) if alu_enabled else None}
    # prune stale body files
    wanted = {f'body_{r["target"]:016x}.c' for r in ok}
    for stale in srcdir.glob('body_*.c'):
        if stale.name not in wanted:
            stale.unlink()

    entries = {f'{r["target"]:016x}': {'image_sha256': r['image_sha256'],
               'source_sha256': r['source_sha256'], 'extras': r['extras'],
               'instructions': r.get('instructions'),
               'unsupported_sites': r.get('unsupported_sites', 0)} for r in ok}
    index_path.write_text(json.dumps({'lifter_hash': lifter_hash,
        'runtime_sha256': G['runtime_sha'], 'entries': entries}, indent=1))
    report.update(
        lifted_ok=len(ok), lifted_failed=len(failed), relift_reused=reuse,
        lift_seconds=round(lift_seconds, 1),
        bodies_with_untranslated_sites=sum(1 for r in ok if r['unsupported_sites']),
        untranslated_sites_total=sum(r['unsupported_sites'] for r in ok),
        lift_failures_by_reason={k: len(v) for k, v in sorted(reasons.items(), key=lambda kv: -len(kv[1]))},
        lift_failures_examples={k: [hex(t) for t in v[:3]] for k, v in reasons.items()})

    # unity groups: content-addressed, one file per group of consecutive targets
    group_bytes = []
    for i in range(0, len(ok), args.group_size):
        members = ok[i:i + args.group_size]
        gh = hashlib.sha256(b'aot-group-v1')
        gh.update(G['runtime_sha'].encode() + b'\0' + sha(ah).encode() + b'\0')
        for r in members:
            gh.update(f'{r["target"]:016x}:{r["source_sha256"]}'.encode() + b'\0')
        # Canonical body identities stay JIT-compatible. Derived native objects
        # must also identify transformed source and the selected helper bytes.
        if perf_headers:
            for name, data in sorted(perf_headers.items()):
                gh.update(name.encode() + b'\0' + sha(data).encode() + b'\0')
            for r in members:
                gh.update(sha((srcdir / f'body_{r["target"]:016x}.c').read_bytes()).encode() + b'\0')
        name = f'group_{gh.hexdigest()[:12]}'
        text = ''.join(f'#include "body_{r["target"]:016x}.c"\n' for r in members)
        group_bytes.append(name)
        write_if_changed(srcdir / (name + '.c'), text.encode())
    for stale in srcdir.glob('group_*.c'):
        if stale.name[:-2] not in {g for g in group_bytes}:
            stale.unlink()
    report['groups'] = len(group_bytes)

    # bundle table + manifest (same ABI/manifest contract as body_bundle64)
    table = ['#include "body_abi64.h"',
             'typedef struct { uint64_t target; const char *image_sha256; const char *source_sha256; const SeBodyAbi64 *(*abi)(void); SeBodyEntry64 entry; } SeBodyBundleRecord64;',
             'const char *se_body_bundle_runtime_sha256(void) __attribute__((visibility("default")));',
             f'const char *se_body_bundle_runtime_sha256(void){{return "{G["runtime_sha"]}";}}']
    for r in ok:
        n = f'body_{r["target"]:016x}'
        table.append(f'extern const SeBodyAbi64 *se_body_abi_{n}(void); extern int se_body_entry_{n}(SeCpu*);')
    table.append('static const SeBodyBundleRecord64 records[] = {')
    table.extend(f'{{UINT64_C(0x{r["target"]:x}),"{r["image_sha256"]}","{r["source_sha256"]}",se_body_abi_body_{r["target"]:016x},se_body_entry_body_{r["target"]:016x}}},' for r in ok)
    table += ['};',
              'const SeBodyBundleRecord64 *se_body_bundle_find64(uint64_t target) __attribute__((visibility("default")));',
              'const SeBodyBundleRecord64 *se_body_bundle_find64(uint64_t target){size_t lo=0,hi=sizeof(records)/sizeof(records[0]);while(lo<hi){size_t mid=lo+(hi-lo)/2;if(records[mid].target<target)lo=mid+1;else hi=mid;}return lo<sizeof(records)/sizeof(records[0])&&records[lo].target==target?&records[lo]:0;}',
              'size_t se_body_bundle_count64(void) __attribute__((visibility("default")));',
              'size_t se_body_bundle_count64(void){return sizeof(records)/sizeof(records[0]);}']
    write_if_changed(srcdir / 'bundle_table.c', ('\n'.join(table) + '\n').encode())
    (dest / 'manifest.json').write_text(json.dumps({'format': 1, 'count': len(ok),
        'runtime_sha256': G['runtime_sha'], 'main_image_sha256': MAIN_SHA,
        'entries': [{'target': hex(r['target']), 'image_sha256': r['image_sha256'],
                     'source_sha256': r['source_sha256']} for r in ok]}, indent=2) + '\n')

    if args.skip_compile:
        (dest / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
        print(json.dumps({k: v for k, v in report.items() if k != 'lift_failures_examples'}, indent=2))
        return

    variants = {'host-perf': (args.host_cc, ['-std=gnu11', '-O1', '-ffp-contract=off', '-pthread',
                                            '-fPIC','-ftls-model=global-dynamic', '-fvisibility=hidden', '-DSE64_TAIL_TRAMPOLINE=1']),
                'arm64': (args.arm_cc, ['-std=gnu11', '-O2', '-ffp-contract=off', '-pthread',
                                        '-fPIC','-ftls-model=global-dynamic', '-fvisibility=hidden', '-DSE64_TAIL_TRAMPOLINE=1'])}
    if compact:
        variants={k:(cc,flags+['-include','compact_boundary64.h']) for k,(cc,flags) in variants.items()}
    if getattr(args, 'inline_safepoint', False):
        variants = {k: (cc, flags + ['-DSE64_INLINE_SAFEPOINT=1']) for k, (cc, flags) in variants.items()}
    if getattr(args,'block_observer_guard',False):
        variants={k:(cc,flags+['-DSE64_INLINE_SAFEPOINT=1','-DSE64_BLOCK_OBSERVER_GUARD=1']) for k,(cc,flags) in variants.items()}
    if getattr(args,'fast_scheduler',False):
        variants={k:(cc,flags+([] if '-DSE64_INLINE_SAFEPOINT=1' in flags else ['-DSE64_INLINE_SAFEPOINT=1'])) for k,(cc,flags) in variants.items()}
    if getattr(args,'fast_region_hit',False):
        variants={k:(cc,flags+['-DSE64_FAST_REGION_HIT64=1']) for k,(cc,flags) in variants.items()}
    if getattr(args,'inline_memory',False):
        variants={k:(cc,flags+['-DSE64_INLINE_MEMORY=1']) for k,(cc,flags) in variants.items()}
    if getattr(args,'region_lookup',False) and not getattr(args,'cache_body_tls',False):
        raise ValueError('--region-lookup requires --cache-body-tls')
    if getattr(args,'region_index',False) or getattr(args,'region_lookup',False) or region_sites:
        variants={k:(cc,flags+['-DSE64_REGION_INDEX=1']) for k,(cc,flags) in variants.items()}
    if getattr(args,'region_lookup',False):
        variants={k:(cc,flags+['-DSE64_REGION_LOOKUP64=1']) for k,(cc,flags) in variants.items()}
    if getattr(args,'region_epoch',False):
        variants={k:(cc,flags+['-DSE64_REGION_EPOCH64=1']+(['-DSE64_REGION_FAST64=1'] if getattr(args,'region_fast',False) else [])) for k,(cc,flags) in variants.items()}
    if getattr(args,'region_persist',False):
        variants={k:(cc,flags+['-DSE64_REGION_PERSIST64=1']) for k,(cc,flags) in variants.items()}
    if getattr(args,'direct_calls',False):
        variants={k:(cc,flags+['-DSE64_DIRECT_CALLS=1']) for k,(cc,flags) in variants.items()}
    if getattr(args,'host_tlsdesc',False):
        variants={k:(cc,flags+(['-mtls-dialect=gnu2'] if k.startswith('host') else [])) for k,(cc,flags) in variants.items()}
    if args.variants:
        variants = {k: v for k, v in variants.items() if k in args.variants.split(',')}
    builds = []
    project = next(q for q in root.parents if (q / '.work').is_dir() and (q / 'tools').is_dir())
    for label, (cc, flags) in variants.items():
        fh = sha((cc + ' '.join(flags)).encode())[:8]
        objdir = f'obj/{label}-{fh}'
        (dest / objdir.split('/')[0]).mkdir(exist_ok=True)
        makefile = dest / f'Makefile.{label}'
        write_if_changed(makefile, (
            'CC := ' + cc + '\nCFLAGS := ' + ' '.join(flags) + '\nOBJDIR := ' + objdir + '\n'
            'OUTPUT := /bundle/libse64bodybundle-' + label + '.so\n'
            'GROUPS := $(wildcard src/group_*.c)\n'
            'OBJS := $(patsubst src/%.c,$(OBJDIR)/%.o,$(GROUPS)) $(OBJDIR)/bundle_table.o\n'
            'all: $(OUTPUT)\n'
            '$(OUTPUT): $(OBJS) Makefile.'+label+'\n\t@$(CC) -shared -o $@ $(OBJS) '+ ' '.join(binding['link_flags'])+' -lm -ldl\n'
            '$(OBJDIR)/%.o: src/%.c\n\t@mkdir -p $(OBJDIR)\n\t@$(CC) $(CFLAGS) -I/bundle/src -c $< -o $@\n').encode())
        t = time.monotonic()
        cmd = f'make -j{args.compile_jobs} -f Makefile.{label}'
        cp = docker_run(args, dest, cmd)
        if cp.returncode:
            raise RuntimeError(label + ' build failed: ' + cp.stdout[-2000:] + cp.stderr[-3000:])
        output = dest / f'libse64bodybundle-{label}.so'
        tls_report = require_dynamic_tls(output)
        rec = {'variant': label, 'compiler': cc, 'flags': flags, 'seconds': round(time.monotonic() - t, 1),
               'bytes': output.stat().st_size, 'tls_gate': tls_report, 'objects': len(list((dest / objdir).glob('*.o'))),
               'reused_objects': sum(1 for g in group_bytes
                                      if (dest / objdir / (g + '.o')).exists())}
        if label.startswith('host'):
            harness = dest / 'verify_aot_bundle64'
            vroot = f'/project/{root.relative_to(project)}'
            hc = f'gcc -std=gnu11 -O1 -I/bundle/src -I{vroot} {vroot}/verify_aot_bundle64.c -ldl -o /bundle/verify_aot_bundle64'
            if getattr(args,'managed_identity',False):
                hc += f' -pthread {vroot}/managed_identity64.c {vroot}/direct_memory64.c {vroot}/identity_access64.S -Wl,--export-dynamic'
            hp = docker_run(args, dest, hc)
            if hp.returncode:
                raise RuntimeError('verifier build failed: ' + hp.stdout[-1000:] + hp.stderr[-2000:])
            vp = docker_run(args, dest, f'/bundle/verify_aot_bundle64 /bundle/{output.name} /bundle/manifest.json')
            if vp.returncode:
                raise RuntimeError('verifier failed: ' + vp.stdout[-1500:] + vp.stderr[-1500:])
            rec['verifier'] = 'PASS'
            rec['verifier_summary'] = vp.stdout.strip().splitlines()[-1] if vp.stdout.strip() else ''
        builds.append(rec)
    report['builds'] = builds
    report['total_seconds'] = round(time.monotonic() - t0, 1)
    (dest / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({k: v for k, v in report.items() if k != 'lift_failures_examples'}, indent=2))

def docker_run(args, dest: Path, inner: str):
    command = ['docker', 'run', '--rm', '--network', 'none', '--cpus', str(args.cpus),
               '--user', str(os.getuid()) + ':' + str(os.getgid()),
               '-v', str(dest) + ':/bundle',
               '-v', str(Path(__file__).resolve().parent) + ':/project:ro',
               '-v', os.environ.get('ANDROID_SDK_ROOT', '/opt/android-sdk') + ':/sdk:ro',
               '-w', '/bundle', '--entrypoint', 'sh', args.docker_image, '-c', inner]
    return subprocess.run(command, capture_output=True, text=True)

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--image', required=True)
    p.add_argument('--output', required=True)
    p.add_argument('--manifests', action='append', required=True,
                   help='glob of asset-local bodies/manifest.json (repeatable)')
    p.add_argument('--local-indirect-targets', required=True)
    p.add_argument('--limit', type=int, default=0, help='uniform sample of N targets (pilot)')
    p.add_argument('--jobs', type=int, default=16, help='parallel lift workers')
    p.add_argument('--group-size', type=int, default=100)
    p.add_argument('--compile-jobs', type=int, default=16)
    p.add_argument('--cpus', type=int, default=16)
    p.add_argument('--variants', default='host-perf,arm64')
    p.add_argument('--skip-compile', action='store_true')
    p.add_argument('--scalar-memory', action='store_true', help='inline checked scalar loads/stores without changing canonical hashes')
    p.add_argument('--fp-inline-targets', help='restrict --fp-inline to a pinned JSON root profile (format 1)')
    p.add_argument('--fp-inline', action='store_true', help='opt-in inline bit-exact FP fast path at constant-kind SSE FP sites (exact helper fallback); bodies include fp_inline64.h; default runtime tokens unchanged')
    p.add_argument('--inline-alu', action='store_true', help='specialize integer widths/conditions with full flag and instruction-boundary semantics')
    p.add_argument('--block-play-min',type=int,default=1,help='with --block-play: blocks shorter than N keep the legacy boundary')
    p.add_argument('--block-locals-min',type=int,default=1,help='with --block-locals: blocks shorter than N keep the legacy boundary')
    p.add_argument('--block-locals',action='store_true',help='opt-in NOSTEP profile (docs/SE64-NOSTEP.md): per-block step accounting with guest GPRs/flags in C locals; excludes --block-play/register spans/block guard')
    p.add_argument('--block-play',action='store_true',help='opt-in CODEGEN10 play profile (per-block step accounting); excludes register spans / block guard')
    p.add_argument('--play-lean',action='store_true',help='with --block-play: one noinline legacy boundary (se_play_legacy64) per body instead of an inlined slow arm per instruction (docs/SE64-LEANCODE.md)')
    p.add_argument('--register-spans',action='store_true',help='opt-in guarded pure-GPR spans with local registers and dead flags; matching INLINE_SAFEPOINT driver enables known-scheduler proof; other hooks retain exact fallback')
    p.add_argument('--block-observer-guard',action='store_true',help='compile optional observer-free block guards; runtime SE64_BLOCK_OBSERVER_GUARD=1 enables them; matching INLINE_SAFEPOINT driver required')
    p.add_argument('--managed-identity',action='store_true',help='compact live-checked scalar helpers; matching managed backing driver required, runtime opt-in')
    p.add_argument('--hwmem-inline',dest='hwmem_inline',action='store_true',help='like --hwmem but inline asm-goto sites with a fault table (se_hw_ex section); implies --hwmem and --managed-identity')
    p.add_argument('--hwmem',action='store_true',help='hardware-checked scalar profile (docs/SE64-HWMEM.md); implies --managed-identity; matching driver must arm it (SE64_HWMEM=1)')
    p.add_argument('--compact-boundaries',action=argparse.BooleanOptionalAction,default=True,help='share complete instruction boundaries (default); --no-compact-boundaries restores expanded runtime boundaries; native CPU/runtime manifest ABI unchanged')
    p.add_argument('--fast-scheduler',action='store_true',help='opt-in known-scheduler instruction gate; matching INLINE_SAFEPOINT driver required; increases native text')
    p.add_argument('--fast-region-hit',action='store_true',help='opt-in checked last-region hit with outlined misses; increases native text; live descriptors/permissions retained')
    p.add_argument('--inline-memory',action='store_true',help='opt-in always-inline memory/observer helpers; dynamic TLS and observer semantics retained')
    p.add_argument('--region-index',action='store_true',help='enable checked managed-region index; compile the driver with the same define and export se_region_index64')
    p.add_argument('--region-lookup',action='store_true',help='opt-in multi-key live descriptor lookup; requires --cache-body-tls and a driver built with SE64_REGION_INDEX=1')
    p.add_argument('--region-sites',action='store_true',help='opt-in address-base descriptor indices in native locals; requires --cache-body-tls and a matching REGION_INDEX driver; all live checks retained')
    p.add_argument('--region-persist',action='store_true',help='opt-in per-thread persistent epoch windows (implies --region-epoch)')
    p.add_argument('--region-hoist',action='store_true',help='opt-in loop-level group arming of epoch windows (implies --region-epoch); matching driver required')
    p.add_argument('--region-fast',action='store_true',help='opt-in fast window front end for scalar 1/2/4/8-byte loads/stores (implies --region-epoch); exact path unchanged on every miss')
    p.add_argument('--region-epoch',action='store_true',help='opt-in epoch-validated memory windows in native locals (implies --region-sites); requires a driver with the memory-map epoch bumps (SE64_REGION_INDEX) and cached body TLS')
    p.add_argument('--direct-calls',action='store_true',help='opt-in C7: site-cached direct transfers for indirect CALL/JMP between bundle bodies (direct_calls64.h; matching driver build option SE64_DIRECT_CALLS=1)')
    p.add_argument('--host-tlsdesc',action='store_true',help='GCC x86-64 HOST DSOs: use dynamic TLS descriptors; ARM flags stay unchanged')
    p.add_argument('--bind-local-functions',action='store_true',help='opt-in bundle-owned function binding; keep exports, runtime imports and weak TLS data unchanged')
    p.add_argument('--cache-body-tls',action='store_true',help='opt-in TLS-cell addresses cached once per body invocation, preserving captured runtime and public ABI')
    p.add_argument('--opaque-body-tls',action='store_true',help='opt-in compiler barrier retaining cached TLS addresses across callbacks; requires --cache-body-tls')
    p.add_argument('--memoize-body-tls',action='store_true',help='opt-in per-thread/TU address memo reducing repeated entry TLS resolutions; requires --cache-body-tls')
    p.add_argument('--inline-safepoint', action='store_true', help='opt in to block-level step/deadline guards; compile the matching driver with -DSE64_INLINE_SAFEPOINT=1 too')
    p.add_argument('--host-cc', default='gcc')
    p.add_argument('--arm-cc', default='/sdk/ndk/27.2.12479018/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android33-clang')
    p.add_argument('--docker-image', default='skyrim-se64-builder:latest')
    args = p.parse_args()
    if getattr(args,'hwmem_inline',False):args.hwmem=True
    if getattr(args,'hwmem',False):args.managed_identity=True
    build(args)

if __name__ == '__main__':
    main()
