#!/usr/bin/env python3
"""Build a private ahead-of-time bundle from HOST body request manifests.

The manifest records targets that were compiled, not executed.  Every target is
decoded and emitted again from its pinned PE image; the emitted source digest
must match the recorded digest before it is accepted.
"""
from __future__ import annotations
from tls_dlopen64 import require_dynamic_tls
from bundle_binding64 import local_function_profile64
import argparse, bisect, hashlib, json, multiprocessing, os, re, shlex, struct, subprocess, sys, time
from pathlib import Path
from bundle_label_index64 import emit_label_index64
from body_softfloat_link64 import make_x87_softfloat_link, needs_x87_softfloat
from cached_tls64 import cached_tls_header64, configure_cached_tls_module64

MAIN_SHA = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
LIMIT = 262144  # binary-searched record table; full Skyrim .pdata plus extras

def sha(data: bytes) -> str: return hashlib.sha256(data).hexdigest()


def resolve_locals_play_priority(locals_targets, play_targets, play_priority):
    """Resolve the block-play / block-locals root overlap for one bundle generation.

    Default (play_priority False) refuses a shared root: the locals body is emitted after the
    play body, so the play body would silently disappear. With play priority the play body wins
    -- it is the cheaper per-instruction shape (no per-instruction RIP store, no
    se_cached_tls_se_instruction_observe64, no se_step, and the epoch ticket is hoisted once per
    block instead of loaded per access) -- and the shared roots are dropped from the locals set.
    Returns (locals_targets_effective, sorted_removed_roots).
    """
    if locals_targets is None: return None, []
    overlap=set(locals_targets)&set(play_targets or ())
    if not overlap: return set(locals_targets), []
    if not play_priority:
        raise ValueError('--block-locals-targets must be disjoint from the block-play roots: %d shared roots (e.g. %s)'%(len(overlap),hex(min(overlap))))
    return set(locals_targets)-overlap, sorted(overlap)
def write_if_changed(path: Path, data: bytes):
    if not path.is_file() or path.read_bytes()!=data: path.write_bytes(data)

def _pass_apply64(job):
    """One per-body derived pass (fork worker): import the module, transform, write."""
    import importlib
    path, module, func, kwargs = job
    fn = getattr(importlib.import_module(module), func)
    derived, counts = fn(Path(path).read_text(), **kwargs)
    write_if_changed(Path(path), derived.encode())
    return counts


def _fp_inline_apply64(path, text, targets=None):
    """Per-body FP-inline pass (the enabled flag depends on the body name)."""
    from fp_inline_codegen64 import configure_fp_inline_module64
    return configure_fp_inline_module64(text, targets is None or Path(path).name in targets)


def _pass_apply_path64(job):
    """Same as _pass_apply64 for a pass that also needs the body path."""
    import importlib
    path, module, func, kwargs = job
    fn = getattr(importlib.import_module(module), func)
    derived, counts = fn(path, Path(path).read_text(), **kwargs)
    write_if_changed(Path(path), derived.encode())
    return counts


def run_body_pass_path64(srcdir, module, func, kwargs, jobs, merge=None):
    paths = [str(p) for p in sorted(Path(srcdir).glob('body_*.c'))]
    if jobs <= 1 or len(paths) < 64:
        for path in paths:
            counts = _pass_apply_path64((path, module, func, kwargs))
            if merge: merge(counts)
        return
    ctx = multiprocessing.get_context('fork')
    with ctx.Pool(jobs) as pool:
        for counts in pool.imap_unordered(_pass_apply_path64,
                                          [(p, module, func, kwargs) for p in paths],
                                          chunksize=32):
            if merge: merge(counts)


def run_body_pass64(srcdir, module, func, kwargs, jobs, merge=None):
    """Apply a derived pass to every body. Per-body work is independent (each pass is a
    text-to-text transform of one file, and every one of them is reversible/idempotent), so
    --jobs fans the same rows out over N fork workers; the merged counts are identical to the
    sequential loop. merge(counts) folds one record into the caller's accumulators."""
    paths = [str(p) for p in sorted(Path(srcdir).glob('body_*.c'))]
    if jobs <= 1 or len(paths) < 64:
        for path in paths:
            counts = _pass_apply64((path, module, func, kwargs))
            if merge: merge(counts)
        return
    ctx = multiprocessing.get_context('fork')
    with ctx.Pool(jobs) as pool:
        for counts in pool.imap_unordered(_pass_apply64,
                                          [(p, module, func, kwargs) for p in paths],
                                          chunksize=32):
            if merge: merge(counts)

RELIFT=False

def diagnostic_exports64(bundle_id):
    """Metadata-only exports; no dispatch or guest state changes."""
    if not re.fullmatch('[0-9a-f]{64}', bundle_id):
        raise ValueError('bundle identity SHA256')
    return [f'const char *se_body_bundle_identity64(void){{return "{bundle_id}";}}',
      'uint64_t se_body_bundle_nearest64(uint64_t target){size_t lo=0,hi=sizeof(records)/sizeof(records[0]);while(lo<hi){size_t m=lo+(hi-lo)/2;if(records[m].target<=target)lo=m+1;else hi=m;}return lo?records[lo-1].target:0;}']
def load_manifest_paths(paths):
    targets = {}
    for path in paths:
        events=json.loads(Path(path).read_text())
        setup=next((e for e in events if e.get('phase')=='setup'),None)
        if not setup or setup.get('image_sha256')!=MAIN_SHA:
            raise ValueError(f'{path}: unexpected or missing pinned main image')
        runtime=setup.get('runtime_sha256')
        if not re.fullmatch('[0-9a-f]{64}',runtime or ''): raise ValueError(f'{path}: runtime SHA')
        for e in events:
            if e.get('phase')!='compiled_NOT_execution': continue
            request=e.get('request','')
            m=re.fullmatch(r'([0-9a-f]{16})-([0-9a-f]{16})',request)
            if not m: raise ValueError(f'{path}: malformed request {request!r}')
            target=int(m.group(2),16)
            row={'target':target,'runtime_sha':runtime,'body_sha':e.get('body_source_sha256'),
                 'image_sha':e.get('image_sha256',MAIN_SHA), 'manifest':str(Path(path)),
                 'request':request}
            prior=targets.get(target)
            if prior and (prior['body_sha'],prior['runtime_sha'],prior['image_sha']) != (row['body_sha'],runtime,row['image_sha']):
                # --relift re-lifts every target anyway; differing recorded digests only reflect lifter versions.
                # (redist targets may carry a main-image default sha in older manifests; the executable
                # ranges in build() re-derive the image for every row anyway.)
                if not RELIFT or prior['runtime_sha']!=runtime:
                    raise ValueError(f'target {target:#x} has incompatible manifest records')
            targets[target]=row
    if not targets: raise ValueError('no compiled_NOT_execution requests found')
    return [targets[t] for t in sorted(targets)]


def validate_harvest_config(config, prior_manifest):
    """An optimized root harvest must be paired with its exact prior bundle.

    Its empty maps omit addresses already handled by that bundle's label table;
    using it standalone would silently lose the omitted bodies. This validates
    only input provenance and does not add or rewrite any guest CFG edges.
    """
    image_sha = config.get('image_sha256')
    if image_sha is not None and image_sha != MAIN_SHA:
        raise ValueError('local-indirect config main image pin mismatch')
    required = config.get('vtarget_harvest', {}).get('required_prior_manifest_sha256')
    if required is None:
        return
    if not re.fullmatch('[0-9a-f]{64}', required) or not prior_manifest:
        raise ValueError('optimized vtarget harvest requires its pinned --prior-bundle-manifest')
    if sha(Path(prior_manifest).read_bytes()) != required:
        raise ValueError('vtarget harvest prior bundle manifest pin mismatch')


def chain_limit_for(im, unwind_entry):
    """chain_limit(target) -> (limit, source) for one pinned image.

    MSVC chained unwind fragments (UNW_FLAG_CHAININFO) are parts of one function:
    the chain-resolved extent is [chain-root begin, max fragment end). For a
    target inside (or at) a chain the limit is that extent's end; for a target
    in a gap between .pdata functions it is the next .pdata start.
    Used ONLY by the bounded retry in lift_target, never by its first attempt."""
    ends, starts = unwind_entry
    frag_parent = {}
    for entry in im.pe.DIRECTORY_ENTRY_EXCEPTION:
        ui = getattr(entry, 'unwindinfo', None)
        if ui is not None and ui.Flags & 4:  # UNW_FLAG_CHAININFO
            try: frag_parent[im.base + entry.struct.BeginAddress] = im.base + ui.get_chained_function_entry().struct.BeginAddress
            except Exception: pass
    children = {}
    for fragment, parent in frag_parent.items(): children.setdefault(parent, []).append(fragment)
    extents = {}
    def extent(root):
        cached = extents.get(root)
        if cached is not None: return cached
        hi = ends.get(root, root); stack = [root]; seen = set()
        while stack:
            begin = stack.pop()
            if begin in seen: continue
            seen.add(begin)
            if ends.get(begin, begin) > hi: hi = ends[begin]
            stack.extend(children.get(begin, ()))
        extents[root] = hi
        return hi
    def chain_limit(target):
        s = target if target in ends else None
        if s is None:
            k = bisect.bisect_right(starts, target)
            if k > 0 and ends[starts[k-1]] > target: s = starts[k-1]
            elif k < len(starts): return starts[k], 'next_pdata_start'
            else: return None, 'none'
        guard = set()
        while s in frag_parent and s not in guard:
            guard.add(s); s = frag_parent[s]
        return extent(s), 'chain_extent'
    return chain_limit


def lift_target(im, target, jumps, unwind_entry, chain_limit):
    """Attempt ladder for one target.

    Attempt 1 reproduces the coordinator's historical bounds, split-function rule
    and budgets exactly, so every historically successful lift stays byte-identical.
    Each later attempt runs only after the previous one raised:
      2. jump-table fallback (historical): drop the local case map, keep the
         dynamic jmp dispatched via se_tail;
      3. bounded retry: budget, span and end from the chain-resolved .pdata
         function extent (or the next .pdata start in a gap); branches leaving
         that extent stay dynamic tails, like attempt 2;
      4. bounded retry without the case map.
    Raises the last attempt's exception when every attempt fails."""
    ends, starts = unwind_entry
    from lift import Function, body_limits_for_span  # lazy: build() prepares sys.path first
    span = max(0, ends.get(target, target) - target)
    local_end = ends.get(target)
    if jumps and target == 0x1410c5600: local_end = 0x1410c5807; span = local_end - target
    bound = local_end if jumps else None
    if target not in ends and not jumps:
        k = bisect.bisect_right(starts, target); inside = k > 0 and ends[starts[k-1]] > target
        if not inside and k < len(starts): bound = starts[k]
    def lift(bound, jumps, budget_span, chain_bounded=False):
        budget, span_limit = body_limits_for_span(budget_span, chain_bounded)
        return Function(im, target, bound, max_instructions=budget,
                        max_span=span_limit, allow_calls=True, allow_tail=True,
                        allow_indirect_calls=True, allow_untranslated=True, local_indirect_targets=jumps)
    try:
        try:
            return lift(bound, jumps, span)
        except Exception:
            if not jumps: raise
            # A jump table whose case blocks leave the split .pdata fragment or hit
            # unsupported instructions: keep the dynamic jmp (cases are own roots).
            bound = None
            if target not in ends:
                k = bisect.bisect_right(starts, target); inside = k > 0 and ends[starts[k-1]] > target
                if not inside and k < len(starts): bound = starts[k]
            fn = lift(bound, None, span)
    except Exception:
        # The walk escaped the primary .pdata fragment: re-lift bounded by the
        # chain-resolved function extent. Budget/span derive from that extent,
        # so a >2048-instruction chained function fits while the walk stays
        # inside one function (never wandering into unrelated code).
        limit, _ = chain_limit(target)
        if limit is None or limit <= target: raise
        try:
            fn = lift(limit, jumps, limit - target, chain_bounded=True)
        except Exception:
            if not jumps: raise
            # Table cases outside the chain extent: dispatch dynamically.
            fn = lift(limit, None, limit - target, chain_bounded=True)
    return fn


def indirect_validator_for(im, unwind_entry):
    """Validator for local-indirect candidate roots (rule shared with jumptable_scan64).

    Returns target -> rejection reason, or None when the candidate decodes as an
    instruction start that joins the CFG reachable from its .pdata function entry
    (cfg_reach64.instruction_start_reason).  Applied only to targets the config
    would newly contribute: manifest, prior-bundle and .pdata sources are unaffected."""
    from cfg_reach64 import reachable_starts, instruction_start_reason
    ends, starts = unwind_entry
    memo = {}
    def decode(pc):
        try:
            return im.decode(pc)
        except ValueError:      # not executable / does not decode there
            return None
    def validator(target):
        # Leaf roots have no .pdata entry at all (MSVC omits unwind info for leaves),
        # so 'no enclosing function' is NOT evidence of a false positive: there the gate
        # can only reject what does not even decode.  Inside a .pdata function the full
        # join/straddle rule applies -- that is where embedded tables and displacement
        # tails show up.
        k = bisect.bisect_right(starts, target)
        entry = starts[k-1] if k else None
        if entry is None or not entry <= target < ends.get(entry, entry):
            return None if decode(target) is not None else f'does not decode at {target:#x} (no .pdata function to check against)'
        if entry not in memo:
            memo[entry] = reachable_starts(decode, entry, ends.get(entry, entry))
        return instruction_start_reason(decode, target, memo[entry], entry, ends.get(entry, entry))
    return validator


# --------------------------------------------------------------------------
# Parallel lift.  Every per-target computation is independent (the pinned
# images, unwind tables and the parsed local-indirect config are read-only),
# and each target writes exactly one file (src/body_<target>.c) through
# write_if_changed, so rows can be lifted in any process without changing a
# single output byte.  The parent consumes the records in target order, hence
# bundle_table.c, manifest.json and build-report.json stay byte-identical to
# the sequential path (which is what --jobs 1 still runs, in-process).
_LIFT_CTX = {}

def _lift_row(row):
    """Lift one target, emit its translation unit, return its bundle record.

    Same statements as the historical sequential loop, in the same order, so
    --jobs 1 reproduces the previous build bit for bit."""
    from lift import EXTENSION_HEADERS
    ctx=_LIFT_CTX
    target=row['target']
    im=ctx['images'][row['image_sha']]
    if not im.executable(target): raise ValueError(f'{target:#x} is not executable in pinned image')
    # Preserve the coordinator's exact bounds, split-function rule and budgets
    # inside lift_target's first attempt; later attempts are bounded retries.
    ends,starts=ctx['unwind'][row['image_sha']]
    jumps=ctx['lit'].get(target)
    failures=[]
    try:
        f=lift_target(im,target,jumps,(ends,starts),ctx['chain'][row['image_sha']])
        body=f.emit(multi_entry=True,block_safepoint=ctx.get('block_observer_guard',False))
        labels=sorted(f.instructions)
        for pc,reason in sorted((hex(pc),reason) for pc,reason in f.untranslated.items()):
            failures.append((pc,reason,'unsupported_instruction'))
        function_name=f.name
    except Exception as error:
        reason=str(error) or type(error).__name__
        body=(f'int se_f_{target:x}(SeCpu*c){{c->rip=UINT64_C(0x{target:x});'
              f'return c->error=SE_TARGET; /* untranslated instruction: {reason.replace("*/", "*")} */}}')
        function_name=f'se_f_{target:x}'
        labels=[target]
        failures.append((hex(target),reason,'function_lift_failure'))
        f=None
    bodysha=sha(body.encode())
    if bodysha!=row['body_sha']:
        # --relift: the manifest only names targets; bodies are re-lifted with the CURRENT lifter
        # (lifter fixes change digests). Without it a digest change stays an explicit error.
        if not ctx['relift']: raise ValueError(f'{target:#x}: relift digest differs from manifest')
    if (f is not None and ctx.get('register_spans',False)
            and (ctx.get('register_span_targets') is None or target in ctx['register_span_targets'])):
        # Hash canonical semantics first; this is a derived native profile.
        body=f.emit(multi_entry=True,block_safepoint=ctx.get('block_observer_guard',False),register_spans=True)
    if (f is not None and ctx.get('block_play',False)
            and (ctx.get('block_play_targets') is None or target in ctx['block_play_targets'])):
        # Canonical semantics were hashed above; play bodies are a derived native profile.
        # With --block-play-targets the play body takes precedence over a register-span body of the same root.
        body=f.emit(multi_entry=True,block_play=ctx['block_play'],play_lean=ctx.get('play_lean',False))
    if (f is not None and ctx.get('block_locals',False)
            and (ctx.get('block_locals_targets') is None or target in ctx['block_locals_targets'])):
        # NOSTEP profile: guest GPRs/flags in C locals inside proven blocks (derived native profile).
        body=f.emit(multi_entry=True,block_locals=ctx['block_locals'])
    extras=[h for h,markers in sorted(EXTENSION_HEADERS.items()) if any(m in body for m in markers)]
    name=f'body_{target:016x}'
    includes=''.join(f'#include "{h}"\n' for h in extras)
    c=('#include "body_abi64.h"\n'+includes+'\n'+body+'\n'
       f'static const SeBodyAbi64 abi_{name}=SE_BODY_ABI_INIT64(UINT64_C(0x{target:x}),"{row["image_sha"]}","{ctx["runtime"]}","{bodysha}");\n'
       f'const SeBodyAbi64 *se_body_abi_{name}(void){{return &abi_{name};}}\n'
       f'int se_body_entry_{name}(SeCpu*c){{return {function_name}(c);}}\n')
    scalar_sites=0
    if ctx.get('scalar_memory'):
        from scalar_codegen64 import scalar_memory_module64
        c,scalar_sites=scalar_memory_module64(c)
    alu_sites=0
    if ctx.get('inline_alu'):
        from alu_codegen64 import inline_alu_module64
        c,alu_sites=inline_alu_module64(c)
    write_if_changed(ctx['srcdir']/(name+'.c'),c.encode())
    headers={}
    for h in extras:
        extra=Path(__file__).with_name(h) if h in ('register_span64.h','block_play64.h','block_locals64.h','play_lean64.h') else ctx['base_bodydir']/h
        # Index snapshots may hold only runtime.h/body_abi64.h; the coordinator copies
        # extension headers from its base directory, which --extension-dir names explicitly.
        if not extra.is_file() and ctx['extension_dir']: extra=ctx['extension_dir']/h
        if not extra.is_file(): raise ValueError(f'{row["request"]}: missing captured extension header {h}')
        headers[h]=extra.read_bytes()
    # labels travel as a packed uint64 array: 226k lists of ints would dominate transfer time.
    return {'target':target,'image_sha':row['image_sha'],'bodysha':bodysha,'name':name,
            'labels':struct.pack('<%dQ'%len(labels),*labels) if labels else b'',
            'static_tails':sorted(f.tails) if f is not None else [],
            'static_calls':sorted(f.calls) if f is not None else [],
            'headers':headers,'failures':failures,'request':row['request'],
            'scalar_memory_sites':scalar_sites,'inline_alu_sites':alu_sites}


def uncovered_static_tails64(records, include_calls=False):
    """Only genuine decoded direct-branch/call edges, never guessed CFG targets."""
    covered = set()
    for record in records:
        packed = record['labels']
        covered.update(struct.unpack('<%dQ' % (len(packed)//8), packed))
        covered.add(record['target'])
    edges = set()
    for record in records:
        img_sha = record['image_sha']
        for target in record.get('static_tails', ()):
            if target not in covered:
                edges.add((img_sha, target))
        if include_calls:
            for target in record.get('static_calls', ()):
                if target not in covered:
                    edges.add((img_sha, target))
    return sorted(edges)


def include_pinned_roots64(by_target, path, runtime, base_manifest, bodydir):
    """Retain explicit immutable-prefix roots, including non-.pdata leaves."""
    data = json.loads(Path(path).read_text())
    if data.get('runtime_sha256') != runtime or data.get('main_image_sha256') != MAIN_SHA:
        raise ValueError('included bundle manifest runtime/image pin mismatch')
    entries = data.get('entries', [])
    if data.get('count') != len(entries) or len({e['target'] for e in entries}) != len(entries):
        raise ValueError('included bundle manifest count / duplicate roots')
    added = []
    for entry in entries:
        target = int(entry['target'], 16)
        if target not in by_target:
            by_target[target] = {'target':target, 'runtime_sha':runtime, 'body_sha':None,
                'image_sha':entry['image_sha256'], 'manifest':base_manifest,
                'request':f'included-{target:016x}', 'bodydir':bodydir}
            added.append(target)
        elif by_target[target]['image_sha'] != entry['image_sha256']:
            raise ValueError('included bundle root image pin conflict')
    return added

def runtime_snapshot64(captured, expected_sha, override=None):
    """Authenticate historical input before choosing an explicit new snapshot.

    Historical request manifests remain unchanged and retain their original
    runtime identity. Re-lifting for a new driver may use a new runtime/ABI
    snapshot; the resulting bundle and every ABI record declare that new SHA.
    Layout and loader admission must still be checked on the resulting ELF.
    """
    captured = Path(captured)
    old = (captured/'runtime.h').read_bytes()
    if sha(old) != expected_sha:
        raise ValueError('base manifest runtime header SHA mismatch')
    selected = Path(override) if override else captured
    runtime = (selected/'runtime.h').read_bytes()
    abi = (selected/'body_abi64.h').read_bytes()
    return runtime, abi, sha(runtime)


def build(args):
    from region_sites64 import validate_options64, header64 as region_site_header64, module64 as region_site_module64
    from stack_private64 import (validate_options64 as stack_private_validate,
                                 header64 as stack_private_header64,
                                 module64 as stack_private_module64)
    region_sites=validate_options64(args)
    if getattr(args,'block_play',False) and getattr(args,'block_observer_guard',False):
        raise ValueError('--block-play excludes --block-observer-guard')
    if getattr(args,'block_play',False) and getattr(args,'register_spans',False) and not getattr(args,'block_play_targets',None):
        raise ValueError('--block-play excludes --register-spans unless --block-play-targets selects the (disjoint-by-precedence) play roots')
    if getattr(args,'block_play_targets',None) and not getattr(args,'block_play',False):
        raise ValueError('--block-play-targets requires --block-play')
    if getattr(args,'play_lean',False) and not getattr(args,'block_play',False):
        raise ValueError('--play-lean requires --block-play')
    if getattr(args,'block_locals',False) and getattr(args,'block_observer_guard',False):
        raise ValueError('--block-locals excludes --block-observer-guard')
    # NOSTEP bodies are a per-root profile. They may share one bundle with the play/span
    # profiles and with the region-site/epoch passes only when the root sets are provably
    # disjoint: every body is then emitted by exactly one profile, and the later derived
    # passes see one text shape per body (see docs/SE64-NOSTEP.md "composition").
    if getattr(args,'block_locals',False) and any(getattr(args,n,False) for n in ('block_play','register_spans','region_sites')) and not getattr(args,'block_locals_targets',None):
        raise ValueError('--block-locals composes with --block-play/--register-spans/--region-sites only through an explicit --block-locals-targets profile whose roots are disjoint from the play/span roots')
    if getattr(args,'block_locals',False) and any(getattr(args,n,False) for n in ('scalar_memory','inline_alu','managed_identity')):
        raise ValueError('--block-locals is not composed with --scalar-memory/--inline-alu/--managed-identity (their site rewriters match SeCpu register text); use the cached-TLS checked memory path')
    if getattr(args,'block_locals_targets',None) and not getattr(args,'block_locals',False):
        raise ValueError('--block-locals-targets requires --block-locals')
    root=Path(__file__).resolve().parent
    sys.path.insert(0,str(root))
    from pe64 import Image
    from lift import Function, EXTENSION_HEADERS
    from redist64 import REDIST
    global RELIFT; RELIFT=bool(args.relift)
    main=Image(args.image)
    if main.sha256!=MAIN_SHA: raise ValueError('main PE pin mismatch')
    if args.manifests:
        rows=load_manifest_paths(args.manifests)
        base_runtime=rows[0]['runtime_sha']
        base_manifest=rows[0]['manifest']
        base_bodydir=Path(base_manifest).parent/(rows[0]['request']+'.src')
        for row in rows:
            row['bodydir']=Path(row['manifest']).parent/(row['request']+'.src')
    else:
        if not (args.pdata_all or args.prior_bundle_manifest) or not getattr(args,'runtime_dir',None):
            raise ValueError('--manifest is required unless --pdata-all/--prior-bundle-manifest and --runtime-dir are provided')
        rows=[]
        base_bodydir=Path(args.runtime_dir)
        base_manifest=str(base_bodydir/'runtime.h')
        base_runtime=sha((base_bodydir/'runtime.h').read_bytes())
    by_target={r['target']:r for r in rows}
    if args.prior_bundle_manifest:
        prior=json.loads(Path(args.prior_bundle_manifest).read_text())
        for e in prior.get('entries',[]):
            target=int(e['target'],16)
            row=by_target.get(target)
            if row is None:
                row={'target':target,'runtime_sha':base_runtime,'body_sha':None,
                     'image_sha':e.get('image_sha256',MAIN_SHA),'manifest':base_manifest,
                     'request':f'prior-{target:016x}','bodydir':base_bodydir,
                     'prior_bundle':True}
                by_target[target]=row
            elif e.get('image_sha256') and row['image_sha'] not in (MAIN_SHA,e['image_sha256']):
                raise ValueError(f'{target:#x}: prior bundle image pin conflicts with manifest')
    included_roots = []
    for path in getattr(args, 'include_bundle_manifest', []) or []:
        included_roots.extend(include_pinned_roots64(by_target,path,base_runtime,base_manifest,base_bodydir))
    if args.pdata_all:
        for entry in main.pe.DIRECTORY_ENTRY_EXCEPTION:
            ui=getattr(entry,'unwindinfo',None)
            flags=getattr(ui,'Flags',0) if ui is not None else 0
            if flags & 4:  # UNW_FLAG_CHAININFO: this is a function fragment.
                continue
            target=main.base+entry.struct.BeginAddress
            by_target.setdefault(target,{'target':target,'runtime_sha':base_runtime,
                'body_sha':None,'image_sha':MAIN_SHA,'manifest':base_manifest,
                'request':f'pdata-{target:016x}','bodydir':base_bodydir,'pdata':True})
        for spec in REDIST:
            for target, _name in spec.get('thunks', {}).values():
                by_target.setdefault(target,{'target':target,'runtime_sha':base_runtime,
                    'body_sha':None,'image_sha':spec['sha256'],'manifest':base_manifest,
                    'request':f'redist-{target:016x}','bodydir':base_bodydir,'pdata':True})
        for prof_attr in ('register_span_targets', 'block_play_targets', 'block_locals_targets', 'fp_inline_targets'):
            prof_path = getattr(args, prof_attr, None)
            if prof_path:
                for raw in json.loads(Path(prof_path).read_text()).get('targets', []):
                    target = int(raw, 16) if isinstance(raw, str) else int(raw)
                    by_target.setdefault(target, {'target': target, 'runtime_sha': base_runtime,
                        'body_sha': None, 'image_sha': MAIN_SHA, 'manifest': base_manifest,
                        'request': f'profile-{target:016x}', 'bodydir': base_bodydir, 'pdata': True})
    for seed_path in getattr(args, 'seed_profile', None) or ():
        for raw in json.loads(Path(seed_path).read_text()).get('targets', []):
            target = int(raw, 16) if isinstance(raw, str) else int(raw)
            by_target.setdefault(target, {'target': target, 'runtime_sha': base_runtime,
                'body_sha': None, 'image_sha': MAIN_SHA, 'manifest': base_manifest,
                'request': f'seed-{target:016x}', 'bodydir': base_bodydir, 'pdata': True})
    if args.local_indirect_targets:
        cfg=json.loads(Path(args.local_indirect_targets).read_text())
        validate_harvest_config(cfg,args.prior_bundle_manifest)
        for raw in cfg.get('functions',{}):
            target=int(raw,16)
            by_target.setdefault(target,{'target':target,'runtime_sha':base_runtime,
                'body_sha':None,'image_sha':MAIN_SHA,'manifest':base_manifest,
                'request':f'indirect-{target:016x}','bodydir':base_bodydir,'local_indirect':True})
    rows=[by_target[t] for t in sorted(by_target)]
    if len(rows)>LIMIT: raise ValueError(f'{len(rows)} targets exceeds {LIMIT} ABI limit')
    dest=Path(args.output).resolve()
    dest.mkdir(parents=True,exist_ok=True)
    srcdir=dest/'src';srcdir.mkdir(exist_ok=True)
    runtime=rows[0]['runtime_sha']
    if any(r['runtime_sha']!=runtime for r in rows): raise ValueError('multiple runtime ABIs in one bundle')
    rh,ah,runtime=runtime_snapshot64(base_bodydir,runtime,getattr(args,'runtime_dir',None))
    for row in rows: row['runtime_sha']=runtime
    write_if_changed(srcdir/'runtime.h',rh);write_if_changed(srcdir/'body_abi64.h',ah)
    wanted={f'body_{r["target"]:016x}.c' for r in rows}
    for stale in srcdir.glob('body_*.c'):
        if stale.name not in wanted: stale.unlink()
    entries=[];extra_files={}
    lift_failures=[]
    failure_counts={}
    images={}; unwind={}
    images[MAIN_SHA]=main
    specs={}
    for spec in REDIST:
        im=Image(spec['private_path'])
        if im.sha256!=spec['sha256'] or im.base!=spec['image_base']: raise ValueError('redistributable pin mismatch: '+spec['name'])
        images[im.sha256]=im; specs[im.sha256]=spec
    for digest,im in images.items():
        ends={a:b for a,b,_ in im.unwind_ranges()};unwind[digest]=(ends,sorted(ends))
    # Bounded-retry support: chain-resolved .pdata extents per pinned image
    # (lift_target's attempts >= 3 only; attempt 1 is unchanged historical logic).
    chain_maps={digest:chain_limit_for(im,unwind[digest]) for digest,im in images.items()}
    # Parse the local-indirect config once (worker context and rejection stats).
    indirect_rejected=[]
    lit={}
    cfg=Path(args.local_indirect_targets) if args.local_indirect_targets else root/'local-indirect-targets.json'
    if cfg.exists():
        data=json.loads(cfg.read_text())
        lit={int(a,16):{int(pc,16):[int(x,16) for x in ts] for pc,ts in js.items()} for a,js in data.get('functions',{}).items()}
    for row in rows:
        # The HOST manifest records the main PE pin at setup; the executable
        # ranges in redist64.py disambiguate the two separately pinned DLLs.
        for digest,spec in specs.items():
            if any(lo<=row['target']<hi for lo,hi in spec['executable_ranges']):
                row['image_sha']=digest
        if row['image_sha'] not in images: raise ValueError(f'{row["request"]}: image SHA is not pinned')
        im=images[row['image_sha']]
        if not im.executable(row['target']): raise ValueError(f'{row["target"]:#x} is not executable in pinned image')
    # Local-indirect candidates that are not an instruction start inside a reachable
    # CFG of their .pdata function are scanner false positives (embedded tables,
    # mid-instruction bytes).  Rejecting them at the merge keeps the fail-closed
    # SE_TARGET stub out of the bundle instead of shipping a body that can never
    # execute; jumptable_scan64.py applies the same rule at the source.
    if args.local_indirect_targets:
        cfg_rows=json.loads(Path(args.local_indirect_targets).read_text())
        validators={}
        rejected=set()
        for raw in cfg_rows.get('functions',{}):
            target=int(raw,16)
            if target in by_target and by_target[target].get('request')!=f'indirect-{target:016x}':
                continue  # already contributed by a manifest/pdata/prior source
            if not images[MAIN_SHA].executable(target):
                why_not='not executable in the pinned main image'
            else:
                digest=next((d for d,s in specs.items() if any(lo<=target<hi for lo,hi in s['executable_ranges'])),MAIN_SHA)
                if digest not in validators:
                    validators[digest]=indirect_validator_for(images[digest],unwind[digest])
                why_not=validators[digest](target)
            if why_not is None: continue
            rejected.add(target)
            indirect_rejected.append({'target':hex(target),'reason':why_not})
        if rejected:
            for target in rejected: del by_target[target]
            rows=[by_target[t] for t in sorted(by_target)]
            if len(rows)>LIMIT: raise ValueError(f'{len(rows)} targets exceeds {LIMIT} ABI limit')
            indirect_rejected.sort(key=lambda e:int(e['target'],16))
            wanted={f'body_{r["target"]:016x}.c' for r in rows}
            for stale in srcdir.glob('body_*.c'):
                if stale.name not in wanted: stale.unlink()
    # Everything below is per-target and independent: the pinned images, unwind
    # tables, chain maps and parsed jump tables are read-only, and each row writes
    # only its own src/body_<target>.c through write_if_changed.  --jobs 1 keeps
    # the historical in-process loop; N>1 fans the same rows out over N workers
    # and consumes their records in target order, so every emitted byte (bodies,
    # bundle_table.c, manifest.json) is identical to the sequential build.
    span_profile=getattr(args,'register_span_targets',None)
    span_targets=None
    if span_profile:
        if not getattr(args,'register_spans',False):
            raise ValueError('--register-span-targets requires --register-spans')
        from bundle_layout64 import read_profile
        span_targets=set(read_profile(span_profile,set(by_target)))
    locals_profile=getattr(args,'block_locals_targets',None)
    locals_targets=None
    play_priority_removed=[]
    if locals_profile:
        from bundle_layout64 import read_profile
        locals_targets=set(read_profile(locals_profile,set(by_target)))
    play_profile=getattr(args,'block_play_targets',None)
    play_targets=None
    if play_profile:
        from bundle_layout64 import read_profile
        play_targets=set(read_profile(play_profile,set(by_target)))
    if locals_targets is not None:
        # The play profile carries the epoch-hoist/region-site derived passes; a root that is
        # both play and locals would silently lose its play body, so that overlap is refused.
        # A span/locals overlap is the shipped precedence (locals is emitted after span, exactly
        # like the play body before it): the span body is replaced, nothing is left half-derived.
        # --block-locals-play-priority resolves the play/locals overlap instead: the play body
        # wins (it is the cheaper per-instruction shape, see docs/SE64-NOSTEP.md "play priority")
        # and the shared roots are removed from the locals set before emission.
        locals_targets,play_priority_removed=resolve_locals_play_priority(
            locals_targets,play_targets,getattr(args,'block_locals_play_priority',False))
    _LIFT_CTX.update(images=images,unwind=unwind,chain=chain_maps,lit=lit,srcdir=srcdir,
                     base_bodydir=base_bodydir,extension_dir=Path(args.extension_dir) if args.extension_dir else None,
                     relift=bool(args.relift),runtime=runtime,
                     block_observer_guard=bool(getattr(args,'block_observer_guard',False)),
                     scalar_memory=bool(getattr(args,'scalar_memory',False)),
                     inline_alu=bool(getattr(args,'inline_alu',False)),
                     register_spans=bool(getattr(args,'register_spans',False)),
                     block_play=(max(1,int(getattr(args,'block_play_min',1))) if getattr(args,'block_play',False) else False),
                     play_lean=bool(getattr(args,'play_lean',False)),
                     register_span_targets=span_targets,block_play_targets=play_targets,
                     block_locals=(max(1,int(getattr(args,'block_locals_min',1))) if getattr(args,'block_locals',False) else False),
                     block_locals_targets=locals_targets)
    jobs=[{'target':r['target'],'image_sha':r['image_sha'],'body_sha':r['body_sha'],'request':r['request']}
          for r in rows]
    t_lift=time.monotonic()
    if args.jobs>1 and len(jobs)>1:
        ctx=multiprocessing.get_context('fork')
        chunk=max(1,min(32,len(jobs)//(args.jobs*16) or 1))
        with ctx.Pool(args.jobs) as pool:
            records=list(pool.imap(_lift_row,jobs,chunksize=chunk))
    else:
        records=[_lift_row(job) for job in jobs]
    tail_closure = []
    tail_outside_image = set()
    want_call_closure = bool(getattr(args, 'static_call_closure', False))
    if getattr(args, 'static_tail_closure', False) or want_call_closure:
        # A split function may tail/call to a leaf block absent from .pdata. Close
        # those exact decoded edges before writing the label index. Existing
        # bodies stay unchanged; every new root is lifted from its pinned PE.
        while True:
            missing = [edge for edge in uncovered_static_tails64(records, include_calls=want_call_closure)
                       if edge not in tail_outside_image]
            additions = []
            for digest, target in missing:
                if not images[digest].executable(target):
                    # Some conservatively scanned functions already contain
                    # invalid control flow. Keep their real fail-closed edge;
                    # never decode outside the owning pinned image.
                    tail_outside_image.add((digest,target))
                    continue
                additions.append({'target':target, 'image_sha':digest,
                                  'body_sha':None, 'request':f'static-tail-{target:016x}'})
            if not additions: break
            if len(records) + len(additions) > LIMIT:
                raise ValueError('static tail/call closure exceeds bundle ABI limit')
            if args.jobs > 1 and len(additions) > 16:
                ctx = multiprocessing.get_context('fork')
                chunk = max(1, min(32, len(additions) // (args.jobs * 8) or 1))
                with ctx.Pool(args.jobs) as pool:
                    new_records = list(pool.imap(_lift_row, additions, chunksize=chunk))
            else:
                new_records = [_lift_row(job) for job in additions]
            for job, rec in zip(additions, new_records):
                records.append(rec)
                rows.append(job)
                tail_closure.append({'target':hex(job['target']), 'image_sha256':job['image_sha']})
        records.sort(key=lambda r:r['target'])
        rows.sort(key=lambda r:r['target'])
    lift_seconds=time.monotonic()-t_lift
    entries=[];extra_files={}
    lift_failures=[]
    failure_counts={}
    for record in records:
        entries.append({'target':record['target'],'image_sha':record['image_sha'],'bodysha':record['bodysha'],
                        'name':record['name'],'labels':list(struct.unpack('<%dQ'%(len(record['labels'])//8),record['labels'])) if record['labels'] else []})
        for address,reason,kind in record['failures']:
            lift_failures.append({'target':hex(record['target']),'address':address,'reason':reason,'kind':kind})
            failure_counts[reason]=failure_counts.get(reason,0)+1
        for h,data in sorted(record['headers'].items()):
            prior=extra_files.get(h)
            if prior is not None and prior!=data: raise ValueError(f'extension header changed within run set: {h}')
            extra_files[h]=data
    if getattr(args,'block_locals',False):
        # block_locals64.h includes block_play64.h; the per-body marker scan only names block_locals64.h.
        extra_files['block_play64.h']=(root/'block_play64.h').read_bytes()
    for h,data in extra_files.items(): write_if_changed(srcdir/h,data)
    if getattr(args,'vector_wide',False) and not getattr(args,'cache_body_tls',False):
        raise ValueError('--vector-wide requires --cache-body-tls')
    opaque_tls=bool(getattr(args,'opaque_body_tls',False))
    memoize_tls=bool(getattr(args,'memoize_body_tls',False))
    if (opaque_tls or memoize_tls) and not getattr(args,'cache_body_tls',False):
        raise ValueError('--opaque-body-tls/--memoize-body-tls require --cache-body-tls')
    epoch_hoist=bool(getattr(args,'epoch_hoist',False))
    if epoch_hoist and not (getattr(args,'cache_body_tls',False) and getattr(args,'region_fast',False) and getattr(args,'block_play',False)):
        raise ValueError('--epoch-hoist requires --cache-body-tls, --region-fast and --block-play')
    if epoch_hoist and getattr(args,'region_hoist',False):
        raise ValueError('--epoch-hoist cannot be combined with --region-hoist (the loop-hoist arming path owns its own epoch read)')
    pass_jobs=max(1,int(getattr(args,'jobs',1)))
    ptr_flat=bool(getattr(args,'ptr_flat',False))
    if ptr_flat and not getattr(args,'cache_body_tls',False):
        raise ValueError('--ptr-flat requires --cache-body-tls')
    if ptr_flat and not getattr(args,'region_epoch',False):
        raise ValueError('--ptr-flat requires the --region-epoch profile (a flat window is only valid against a live memory-map epoch)')
    tls_header,tls_names=cached_tls_header64(rh.decode(),(root/'scalar_memory64.h').read_text(),opaque_addresses=opaque_tls,memoize_addresses=memoize_tls,vector_wide=bool(getattr(args,'vector_wide',False)),ptr_flat=ptr_flat) if getattr(args,'cache_body_tls',False) else ('',[])
    tls_sites=0
    region_site_counts={'sites':0,'slots':0,'functions':0}
    region_hoist_counts={'loops':0,'groups':0,'sites':0,'rejected_loops':0}
    if tls_header:
        write_if_changed(srcdir/'region_lookup64.h',(root/'region_lookup64.h').read_bytes())
        write_if_changed(srcdir/'cached_tls_helpers64.h',tls_header.encode())
        def _tls_merge(counts):
            nonlocal tls_sites
            tls_sites+=counts
        run_body_pass64(srcdir,'cached_tls64','configure_cached_tls_module64',{'names':tls_names},pass_jobs,_tls_merge)
    epoch_hoist_counts={'bodies':0,'leaders':0,'guards':0,'accesses':0}
    stack_private=stack_private_validate(args)
    if region_sites:
        region_header=(root/'region_sites64.h').read_text()
        epoch_=bool(getattr(args,'region_epoch',False))
        site_header=region_site_header64(rh.decode(),epoch=epoch_,hoist=bool(getattr(args,'region_hoist',False)),fast=bool(getattr(args,'region_fast',False)),vector_wide=bool(getattr(args,'vector_wide',False)),epoch_ticket=epoch_hoist)
        if not epoch_hoist:write_if_changed(srcdir/'region_sites64.h',region_header.encode())
        write_if_changed(srcdir/'region_site_access64.h',site_header.encode())
        if epoch_:write_if_changed(srcdir/'region_epoch64.h',(root/'region_epoch64.h').read_bytes())
        def _site_merge(counts):
            for key in('sites','slots','functions'):region_site_counts[key]+=counts[key]
            for key in region_hoist_counts:region_hoist_counts[key]+=counts.get('hoist',{}).get(key,0)
        run_body_pass64(srcdir,'region_sites64','module64',{'epoch':epoch_,'hoist':bool(getattr(args,'region_hoist',False)),'persist':bool(getattr(args,'region_persist',False))},pass_jobs,_site_merge)
    # --stack-private runs before --epoch-hoist: its classifier reads the address argument
    # by position (ADDR_ARG), which is the shipped 5-argument region-site call; the epoch
    # ticket adds a second argument, so a hoisted call would be classified by position
    # wrongly. After the rename the relaxed sites are `*_priv(...)` and keep their own
    # ordered epoch read (the hoist regex does not match them), which is exactly the
    # documented profile: a relaxed private-stack access is never given a ticket.
    stack_private_counts={'bodies':0,'accesses':0,'stack_addr':0,'relaxable':0,
                          'rejected_escape':0,'rejected_pivot':0}
    if stack_private:
        write_if_changed(srcdir/'stack_private64.h',stack_private_header64(epoch_ticket=epoch_hoist).encode())
        def _priv_merge(counts):
            for key in stack_private_counts:stack_private_counts[key]+=counts.get(key,0)
        run_body_pass64(srcdir,'stack_private64','module64',{},pass_jobs,_priv_merge)
    if epoch_hoist:
        from epoch_hoist64 import header64 as epoch_hoist_header64, module64 as epoch_hoist_module64
        write_if_changed(srcdir/'region_sites64.h',epoch_hoist_header64(region_header,'region_sites64.h').encode())
        def _hoist_merge(counts):
            epoch_hoist_counts['bodies']+=counts['applied']
            for key in('leaders','guards','accesses'):epoch_hoist_counts[key]+=counts[key]
        run_body_pass64(srcdir,'epoch_hoist64','apply64',{},pass_jobs,_hoist_merge)
    if getattr(args,'managed_identity',False):
        from managed_identity_recipe64 import module64 as managed_module64, header_bytes64, hwmem_mode64
        write_if_changed(srcdir/'managed_identity64.h',header_bytes64(root,hwmem_mode64(args)))
        for path in sorted(srcdir.glob('body_*.c')):
            write_if_changed(path,managed_module64(path.read_text()).encode())
    fp_inline_sites=0
    if getattr(args,'fp_inline',False):
        from fp_inline_codegen64 import configure_fp_inline_module64,HEADERS as fp_inline_headers
        for name in fp_inline_headers:write_if_changed(srcdir/name,(root/name).read_bytes())
        fp_targets=None
        if getattr(args,'fp_inline_targets',None):
            from bundle_layout64 import read_profile
            fp_targets={'body_%016x.c'%x for x in read_profile(args.fp_inline_targets,set(by_target))}
        def _fp_merge(counts):
            nonlocal fp_inline_sites
            fp_inline_sites+=counts
        run_body_pass_path64(srcdir,'body_bundle64','_fp_inline_apply64',{'targets':fp_targets},pass_jobs,_fp_merge)
    if getattr(args,'scalar_memory',False):
        write_if_changed(srcdir/'scalar_memory64.h',(root/'scalar_memory64.h').read_bytes())
    if getattr(args,'inline_alu',False):
        write_if_changed(srcdir/'alu_inline64.h',(root/'alu_inline64.h').read_bytes())
    if any(getattr(args,name,False) for name in ('register_spans','fast_scheduler','inline_safepoint','block_observer_guard','block_play','block_locals')):
        write_if_changed(srcdir/'execution_state64.h',(root/'execution_state64.h').read_bytes())
    binding=local_function_profile64(getattr(args,'bind_local_functions',False))
    compact=bool(getattr(args,'compact_boundaries',True))
    if compact:
        for name in ('compact_boundary64.h','execution_state64.h'):
            write_if_changed(srcdir/name,(root/name).read_bytes())
    metadata={'format':1,'count':len(rows),'runtime_sha256':runtime,'main_image_sha256':MAIN_SHA,
      'entries':[{'target':hex(e['target']),'image_sha256':e['image_sha'],'source_sha256':e['bodysha']} for e in entries]}
    bundle_id=sha(json.dumps(metadata,sort_keys=True,separators=(',',':')).encode())
    metadata['bundle_id_sha256']=bundle_id
    table=['#include "body_abi64.h"','typedef struct { uint64_t target; const char *image_sha256; const char *source_sha256; const SeBodyAbi64 *(*abi)(void); SeBodyEntry64 entry; } SeBodyBundleRecord64;',f'const char *se_body_bundle_runtime_sha256(void){{return "{runtime}";}}']
    for e in entries:
        name=e['name'];table.append(f'extern const SeBodyAbi64 *se_body_abi_{name}(void); extern int se_body_entry_{name}(SeCpu*);')
    table.append('static const SeBodyBundleRecord64 records[] = {')
    table.extend(f'{{UINT64_C(0x{e["target"]:x}),"{e["image_sha"]}","{e["bodysha"]}",se_body_abi_{e["name"]},se_body_entry_{e["name"]}}},' for e in entries)
    table.append('};')
    # Dispatch lookup index: open-addressing hash (linear probe, power-of-two
    # capacity >= 2x records) replaces the ~18-probe binary search over the
    # ~9 MB record table; find64 does ~1.05 probes and one records[] touch.
    # Same mixing as body_loader64.h / se_prof_aggregate.
    hash_cap = 1 << max(4, (len(entries) * 2 - 1).bit_length())
    hash_mask = hash_cap - 1
    target_hash = [0] * hash_cap
    for i, e in enumerate(entries):
        h = ((e['target'] * 0x9e3779b97f4a7c15) & 0xFFFFFFFFFFFFFFFF) >> 40 & hash_mask
        while target_hash[h]:
            h = (h + 1) & hash_mask
        target_hash[h] = i + 1
    probes = 0
    for i, e in enumerate(entries):  # sanity: replay every lookup against the emitted layout
        h = ((e['target'] * 0x9e3779b97f4a7c15) & 0xFFFFFFFFFFFFFFFF) >> 40 & hash_mask
        n = 1
        while target_hash[h] != i + 1:
            h = (h + 1) & hash_mask
            n += 1
        probes += n
    # Integer owner indexes keep millions of native label pointers out of
    # .data.rel.ro and the dynamic relocation table. The public lookup returns
    # the same records[] pointer as before; this changes only private storage.
    label_table, label_index_report = emit_label_index64(entries)
    table += ( [f'static const uint32_t target_hash[{hash_cap}] = {{'] +
      [','.join(str(v) for v in target_hash[i:i+16])+',' for i in range(0, hash_cap, 16)] +
      ['};',
      'const SeBodyBundleRecord64 *se_body_bundle_find64(uint64_t target){'
      'const size_t mask=sizeof(target_hash)/sizeof(target_hash[0])-1;'
      'size_t h=(size_t)((target*UINT64_C(0x9e3779b97f4a7c15))>>40)&mask;'
      'for(;;){const uint32_t v=target_hash[h];if(!v)return 0;'
      'if(records[v-1].target==target)return &records[v-1];h=(h+1)&mask;}}',
      'size_t se_body_bundle_count64(void){return sizeof(records)/sizeof(records[0]);}'])
    table += label_table
    table += diagnostic_exports64(bundle_id)
    write_if_changed(srcdir/'bundle_table.c',('\n'.join(table)+'\n').encode())
    sources=sorted(srcdir.glob('*.c'))
    x87_body = any(needs_x87_softfloat(path.read_text()) for path in srcdir.glob('body_*.c'))
    (dest/'manifest.json').write_text(json.dumps(metadata,indent=2)+'\n')
    report={'targets':len(rows),'output':str(dest),'runtime_sha256':runtime,
      'runtime_snapshot':{'explicit_override':bool(getattr(args,'runtime_dir',None)),
                          'source':str(getattr(args,'runtime_dir',None) or base_bodydir),
                          'captured_runtime_sha256':base_runtime,
                          'selected_runtime_sha256':runtime},
      'local_function_binding':binding,
      'cached_body_tls':{'enabled':bool(tls_header),'default':False,'sites':tls_sites,
                         'helper_sha256':sha(tls_header.encode()) if tls_header else None},
      'region_sites':{'enabled':region_sites,'default':False,'epoch':bool(getattr(args,'region_epoch',False)),'hoist':bool(getattr(args,'region_hoist',False)),'persist':bool(getattr(args,'region_persist',False)),**({'fast':True} if getattr(args,'region_fast',False) else {}),'hoisted':region_hoist_counts,**region_site_counts,
                      'maximum_slots_per_function':256,'requires_matching_driver_region_index':True,
                      'header_sha256':sha((root/'region_sites64.h').read_bytes()) if region_sites else None,
                      'access_header_sha256':sha(site_header.encode()) if region_sites else None},
      'ptr_flat':{'enabled':ptr_flat,'default':False,'requires':['cache_body_tls','region_epoch'],
                  'slots':64,'header_sha256':sha((srcdir/'cached_tls_helpers64.h').read_bytes()) if ptr_flat else None},
      'stack_private':{'enabled':stack_private,'default':False,**stack_private_counts,
                       'header_sha256':sha((srcdir/'stack_private64.h').read_bytes()) if stack_private else None,
                       'requires':['--region-fast'],'scope':'RSP-based accesses in bodies whose frame never escapes'},
      'register_spans':{'enabled':bool(getattr(args,'register_spans',False)),'default':False,
                        'selected_targets':len(span_targets) if span_targets is not None else None,
                        'profile_sha256':sha(Path(span_profile).read_bytes()) if span_profile else None,
                        'scheduler_fastpath_requires_matching_driver_inline_safepoint':True,
                        'header_sha256':sha((root/'register_span64.h').read_bytes()) if getattr(args,'register_spans',False) else None},
      'block_observer_guard':{'compiled':bool(getattr(args,'block_observer_guard',False)),'runtime_key':'SE64_BLOCK_OBSERVER_GUARD','default':0,'requires_matching_driver_inline_safepoint':True},
      'epoch_hoist':{'enabled':epoch_hoist,'default':False,'requires':['cache_body_tls','region_fast','block_play'],
                     'in_profile_bodies':epoch_hoist_counts['bodies'],'block_leaders':epoch_hoist_counts['leaders'],
                     'slow_boundaries':epoch_hoist_counts['guards'],'accesses':epoch_hoist_counts['accesses'],
                     'epoch_value_per_fast_block':True,'ticket_local':'se_epoch_ticket_local64',
                     'invalid_ticket':'SE_EPOCH_TICKET_NONE64','invalidate_on_import_dispatch':True,
                     'derived_headers':['region_sites64.h','region_site_access64.h']},
      'block_play':{'enabled':bool(getattr(args,'block_play',False)),'default':False,'min_block':int(getattr(args,'block_play_min',1)),
                    'selected_targets':len(play_targets) if play_targets is not None else None,
                    'profile_sha256':sha(Path(play_profile).read_bytes()) if play_profile else None,
                    'precedence_over_register_spans':bool(play_profile and getattr(args,'register_spans',False)),
                    'header_sha256':sha((root/'block_play64.h').read_bytes()) if getattr(args,'block_play',False) else None,
                    'lifter_sha256':sha((root/'lift.py').read_bytes()) if getattr(args,'block_play',False) else None},
      'play_lean':{'enabled':bool(getattr(args,'play_lean',False)),'default':False,
                   'requires':['block_play'],'slow_arm':'se_play_legacy64',
                   'header_sha256':sha((root/'play_lean64.h').read_bytes()) if getattr(args,'play_lean',False) else None},
      'block_locals':{'enabled':bool(getattr(args,'block_locals',False)),'default':False,'min_block':int(getattr(args,'block_locals_min',1)),
                      'selected_targets':len(locals_targets) if locals_targets is not None else None,
                      'play_priority':bool(getattr(args,'block_locals_play_priority',False)),
                      'play_priority_removed':len(play_priority_removed),
                      'play_priority_removed_sha256':sha(json.dumps([f'0x{t:x}' for t in play_priority_removed]).encode()) if getattr(args,'block_locals_play_priority',False) else None,
                      'profile_sha256':sha(Path(locals_profile).read_bytes()) if locals_profile else None,
                      'header_sha256':sha((root/'block_locals64.h').read_bytes()) if getattr(args,'block_locals',False) else None,
                      'generator_sha256':sha((root/'block_locals64.py').read_bytes()) if getattr(args,'block_locals',False) else None,
                      'lifter_sha256':sha((root/'lift.py').read_bytes()) if getattr(args,'block_locals',False) else None},
      'managed_identity':{'enabled':bool(getattr(args,'managed_identity',False)), 'header_sha256':sha(__import__('managed_identity_recipe64').header_bytes64(root,__import__('managed_identity_recipe64').hwmem_mode64(args))) if getattr(args,'managed_identity',False) else None,'hwmem':__import__('managed_identity_recipe64').hwmem_mode64(args)},
      'compact_boundaries':{'enabled':compact,'default':True,
                            'header_sha256':sha((root/'compact_boundary64.h').read_bytes()) if compact else None},
      'scalar_memory':{'enabled':bool(getattr(args,'scalar_memory',False)),
                       'sites':sum(r['scalar_memory_sites'] for r in records),
                       'header_sha256':sha((root/'scalar_memory64.h').read_bytes()) if getattr(args,'scalar_memory',False) else None},
      'vector_wide':{'enabled':bool(getattr(args,'vector_wide',False)),'default':False},
      'fp_inline':{'enabled':bool(getattr(args,'fp_inline',False)),'default':False,'sites':fp_inline_sites,
                   'header_sha256':sha((root/'fp_inline64.h').read_bytes()) if getattr(args,'fp_inline',False) else None,
                   'core_header_sha256':sha((root/'fp_fast_core64.h').read_bytes()) if getattr(args,'fp_inline',False) else None},
      'inline_alu':{'enabled':bool(getattr(args,'inline_alu',False)),
                    'sites':sum(r['inline_alu_sites'] for r in records),
                    'header_sha256':sha((root/'alu_inline64.h').read_bytes()) if getattr(args,'inline_alu',False) else None},
      'static_tail_closure':{'enabled':bool(getattr(args,'static_tail_closure',False)), 'added':tail_closure, 'outside_image':[{'image_sha256':dg,'target':hex(t)} for dg,t in sorted(tail_outside_image)]},
      'find_index':{'capacity':hash_cap,'avg_probes':round(probes/len(entries),3)},
      'label_index':label_index_report,
      'included_bundle_roots':[hex(t) for t in included_roots],
      'included_bundle_manifests':[{'path':str(path),'sha256':sha(Path(path).read_bytes())} for path in getattr(args,'include_bundle_manifest',[]) or []],
      'target_sources':{'manifests':len(args.manifests),'prior_bundle':bool(args.prior_bundle_manifest),
                        'pdata_all':bool(args.pdata_all),'local_indirect_targets':bool(args.local_indirect_targets)},
      'lift':{'jobs':args.jobs,'seconds':round(lift_seconds,1),'targets':len(rows)},
      'local_indirect_rejected':indirect_rejected,
      'lift_failures':lift_failures,'lift_failure_counts':failure_counts}
    if opaque_tls:
        report['cached_body_tls']['opaque_addresses']=True
    if memoize_tls:
        report['cached_body_tls']['memoized_addresses']=True
    if args.build:
        variants=[('host-perf',args.host_cc,['-std=gnu11','-O2','-ffp-contract=off','-pthread','-fPIC','-ftls-model=global-dynamic','-DSE64_TAIL_TRAMPOLINE=1','-I/bundle/src']),
                  ('host-asan',args.host_cc,['-std=gnu11','-O1','-pthread','-fPIC','-ftls-model=global-dynamic','-fsanitize=address,undefined','-fno-sanitize-recover=all','-DSE64_TAIL_TRAMPOLINE=1','-I/bundle/src']),
                  ('arm64',args.arm_cc,['-std=gnu11','-O2','-ffp-contract=off','-pthread','-fPIC','-ftls-model=global-dynamic','-DSE64_TAIL_TRAMPOLINE=1','-I/bundle/src'])]
        builds=[]
        # The project root holds both .work and tools (works from tools/se64 and from worktrees).
        project=next(q for q in root.parents if (q/'.work').is_dir() and (q/'tools').is_dir())
        try: daemon_dest=dest.resolve()
        except ValueError: daemon_dest=dest
        softfloat_mounts=[]
        softfloat_paths={}
        archive_options=(('host',args.softfloat_host_archive),('arm64',args.softfloat_arm_archive)) if x87_body else ()
        for variant,archive_arg in archive_options:
            if not archive_arg: continue
            archive=Path(archive_arg).resolve()
            try:
                softfloat_paths[variant]='/project/'+archive.relative_to(project.resolve()).as_posix()
            except ValueError:
                container_archive=f'/softfloat/{variant}.a'
                softfloat_paths[variant]=container_archive
                softfloat_mounts.extend(['-v',f'{archive}:{container_archive}:ro'])
        def run_command(command):
            if not args.docker_image:
                return subprocess.run(command,capture_output=True,text=True)
            mapped=[]
            for item in command:
                value=str(item)
                value=value.replace(str(dest),'/bundle')
                value=value.replace(str(project),'/project')
                value=value.replace(os.environ.get('ANDROID_SDK_ROOT','/opt/android-sdk'),'/sdk')
                mapped.append(value)
            inner=shlex.join(mapped)
            docker=['docker','run','--rm','--network','none','--user',str(os.getuid())+':'+str(os.getgid()),
                '-v',str(project)+':/project:ro','-v',str(daemon_dest)+':/bundle',
                '-v',os.environ.get('ANDROID_SDK_ROOT','/opt/android-sdk')+':/sdk:ro',
                '-w','/bundle','--entrypoint','sh',args.docker_image,'-c',inner]
            docker[2:2]=softfloat_mounts
            return subprocess.run(docker,capture_output=True,text=True)
        if args.variants: variants=[v for v in variants if v[0] in args.variants.split(',')]
        if compact:
            variants=[(label,cc,flags+['-include','compact_boundary64.h']) for label,cc,flags in variants]
        if getattr(args,'block_observer_guard',False):
            variants=[(label,cc,flags+['-DSE64_INLINE_SAFEPOINT=1','-DSE64_BLOCK_OBSERVER_GUARD=1']) for label,cc,flags in variants]
        if getattr(args,'fast_scheduler',False):
            variants=[(label,cc,flags+([] if '-DSE64_INLINE_SAFEPOINT=1' in flags else ['-DSE64_INLINE_SAFEPOINT=1'])) for label,cc,flags in variants]
        if getattr(args,'fast_region_hit',False):
            variants=[(label,cc,flags+['-DSE64_FAST_REGION_HIT64=1']) for label,cc,flags in variants]
        if getattr(args,'inline_memory',False):
            variants=[(label,cc,flags+['-DSE64_INLINE_MEMORY=1']) for label,cc,flags in variants]
        if getattr(args,'region_lookup',False) and not getattr(args,'cache_body_tls',False):
            raise ValueError('--region-lookup requires --cache-body-tls')
        if getattr(args,'region_index',False) or getattr(args,'region_lookup',False) or region_sites:
            variants=[(label,cc,flags+['-DSE64_REGION_INDEX=1']) for label,cc,flags in variants]
        if getattr(args,'region_lookup',False):
            variants=[(label,cc,flags+['-DSE64_REGION_LOOKUP64=1']) for label,cc,flags in variants]
        if getattr(args,'region_epoch',False):
            variants=[(label,cc,flags+['-DSE64_REGION_EPOCH64=1']+(['-DSE64_REGION_FAST64=1'] if getattr(args,'region_fast',False) else [])) for label,cc,flags in variants]
        if getattr(args,'region_persist',False):
            variants=[(label,cc,flags+['-DSE64_REGION_PERSIST64=1']) for label,cc,flags in variants]
        if getattr(args,'host_tlsdesc',False):
            variants=[(label,cc,flags+(['-mtls-dialect=gnu2'] if label.startswith('host') else [])) for label,cc,flags in variants]
        for label,cc,flags in variants:
            output=dest/('libse64bodybundle-'+label+'.so');t=time.monotonic()
            objdir=f'obj/{label}-'+sha((cc+' '+' '.join(flags)).encode())[:12]
            makefile=dest/('Makefile.'+label)
            softfloat_archive = (args.softfloat_arm_archive if label == 'arm64'
                                 else args.softfloat_host_archive)
            # x87 extension bodies call Berkeley SoftFloat through their self-contained
            # header declarations. Link the archive once, at the final bundle link,
            # and keep its implementation symbols private to this DSO.
            softfloat_link = ''
            if x87_body and not softfloat_archive:
                raise ValueError(f'{label} bundle contains x87 bodies; pass the matching PIC SoftFloat archive')
            if x87_body and softfloat_archive:
                archive = Path(softfloat_archive)
                if not archive.is_file():
                    raise FileNotFoundError(f'{label} SoftFloat archive not found: {archive}')
                mapped_archive = softfloat_paths['arm64' if label == 'arm64' else 'host']
                softfloat_link = make_x87_softfloat_link('#include "x87_64.h"', mapped_archive)
            write_if_changed(makefile, ('CC := '+cc+'\nCFLAGS := '+' '.join(flags)+'\nOBJDIR := '+objdir+'\nOUTPUT := /bundle/'+output.name+'\n'
                'SOFTFLOAT_LINK := '+softfloat_link+'\n'
                'SOURCES := $(wildcard src/body_*.c) src/bundle_table.c\nHEADERS := $(wildcard src/*.h)\n'
                'OBJECTS := $(patsubst src/%.c,$(OBJDIR)/%.o,$(SOURCES))\n'
                'all: $(OUTPUT)\n'
                '$(OUTPUT): $(OBJECTS) Makefile.'+label+'\n\t@find $(OBJDIR) -name "*.o" -print > $(OBJDIR)/link.rsp\n\t@$(CC) -shared -o $@ @$(OBJDIR)/link.rsp $(SOFTFLOAT_LINK) '+ ' '.join(binding['link_flags'])+' -lm -ldl\n'
                '$(OBJDIR)/%.o: src/%.c $(HEADERS)\n\t@mkdir -p $(dir $@)\n\t@$(CC) $(CFLAGS) -c $< -o $@\n').encode())
            cmd=['make','-j'+str(args.build_jobs),'-f','Makefile.'+label]
            cp=run_command(cmd)
            if cp.returncode: raise RuntimeError(label+' build failed: '+cp.stderr[-3000:])
            tls_report = require_dynamic_tls(output)
            record={'variant':label,'seconds':round(time.monotonic()-t,2),'bytes':output.stat().st_size,'compiler':cc,'flags':flags,'tls_gate':tls_report,'translation_units':len(sources),'jobs':args.build_jobs}
            if label=='host-perf':
                harness=dest/'verify_body_bundle64';hcmd=shlex.split(args.host_cc)+['-std=gnu11','-O1','-I'+str(srcdir),str(root/'verify_body_bundle64.c'),'-ldl','-o',str(harness)]
                if getattr(args,'managed_identity',False):
                    hcmd += ['-pthread',str(root/'managed_identity64.c'),str(root/'direct_memory64.c'),str(root/'identity_access64.S'),'-Wl,--export-dynamic']
                hp=run_command(hcmd)
                if hp.returncode: raise RuntimeError('HOST verifier build failed: '+hp.stderr[-2000:])
                vp=run_command([str(harness),str(output),str(dest/'manifest.json')])
                if vp.returncode: raise RuntimeError('HOST verifier failed: '+vp.stdout[-1000:]+vp.stderr[-1000:])
                record['verifier']='PASS';record['verifier_summary']=vp.stdout.splitlines()[-1] if vp.stdout else ''
            builds.append(record)
        report['builds']=builds
    (dest/'build-report.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps(report,indent=2))

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--manifest',dest='manifests',action='append',default=[],help='compiled_NOT_execution manifest.json (repeatable; optional with --pdata-all --runtime-dir)')
    p.add_argument('--image',required=True,help='private pinned SkyrimSE.exe')
    p.add_argument('--output',required=True,help='private output directory (never commit generated bodies)')
    p.add_argument('--local-indirect-targets')
    p.add_argument('--prior-bundle-manifest',help='existing bundle manifest whose targets must be retained')
    p.add_argument('--include-bundle-manifest',action='append',default=[],help='retain additional exact roots from a matching pinned bundle manifest (e.g. immutable prefix leaves)')
    p.add_argument('--pdata-all',action='store_true',help='include every non-chained .pdata BeginAddress')
    p.add_argument('--extension-dir',help='coordinator base dir holding lift extension headers (used only when a captured body dir lacks one)')
    p.add_argument('--runtime-dir',help='explicit current runtime.h/body_abi64.h snapshot for the new bundle; historical input pins remain authenticated, output ABI/layout needs separate verification')
    p.add_argument('--build',action='store_true')
    p.add_argument('--static-tail-closure',action='store_true',help='lift missing decoded direct tail targets until the label index is closed')
    p.add_argument('--static-call-closure',action='store_true',help='also close missing decoded direct call targets (non-.pdata leaves and redist internal callees)')
    p.add_argument('--seed-profile',action='append',default=[],help='additional JSON target profile(s) whose roots should be included in the bundle')
    p.add_argument('--relift',action='store_true',help='accept current-lifter bodies whose digest differs from the manifest')
    p.add_argument('--scalar-memory',action='store_true',help='inline checked scalar loads/stores; canonical body hashes, ABI and exact instruction boundaries stay unchanged')
    p.add_argument('--block-observer-guard',action='store_true',help='generate optional observer-free block guards (default: absent); runtime SE64_BLOCK_OBSERVER_GUARD=1 enables them; matching INLINE_SAFEPOINT driver required')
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
    p.add_argument('--stack-private',action='store_true',help='opt-in: guest accesses whose address is RSP-based and whose frame provably never escapes use a plain (relaxed) data access on the fast window hit; requires --region-fast; every miss keeps the ordered path (docs/SE64-STACKPRIVATE.md)')
    p.add_argument('--region-epoch',action='store_true',help='opt-in epoch-validated memory windows in native locals (implies --region-sites); requires a driver with the memory-map epoch bumps (SE64_REGION_INDEX) and cached body TLS')
    p.add_argument('--epoch-hoist',action='store_true',help='opt-in one memory-map epoch ticket per fast block-play block instead of one acquire load per access; requires --cache-body-tls --region-fast --block-play (docs/SE64-EPOCHHOIST.md)')
    p.add_argument('--ptr-flat',action='store_true',help='opt-in thread-level flat pointer window in the cached-TLS se_ptr front end (docs/SE64-SEPTR.md); requires --cache-body-tls --region-epoch; default output unchanged')
    p.add_argument('--host-tlsdesc',action='store_true',help='GCC x86-64 HOST DSOs: use dynamic TLS descriptors; ARM flags stay unchanged')
    p.add_argument('--bind-local-functions',action='store_true',help='opt-in bundle-owned function binding; keep exports, runtime imports and weak TLS data unchanged')
    p.add_argument('--vector-wide',action='store_true',help='opt-in CODEGEN12: aligned 16/8/4-byte guest vector accesses use 2/1/1 ordered wide accesses instead of one ordered access per byte (requires --cache-body-tls)')
    p.add_argument('--cache-body-tls',action='store_true',help='opt-in explicit TLS-cell addresses cached once per body invocation; runtime/SeCpu/export ABI unchanged')
    p.add_argument('--opaque-body-tls',action='store_true',help='opt-in compiler barrier retaining cached TLS addresses across callbacks; requires --cache-body-tls')
    p.add_argument('--memoize-body-tls',action='store_true',help='opt-in per-thread/TU address memo reducing repeated entry TLS resolutions; requires --cache-body-tls')
    p.add_argument('--fp-inline',action='store_true',help='opt-in inline bit-exact FP fast path at constant-kind SSE FP sites (exact helper fallback); default runtime tokens unchanged')
    p.add_argument('--fp-inline-targets',help='restrict --fp-inline to a pinned JSON root profile (format 1); other body C keeps the exact helper calls')
    p.add_argument('--inline-alu',action='store_true',help='specialize integer helper widths and conditions; preserve all flags, steps and safepoints')
    p.add_argument('--register-spans',action='store_true',help='opt-in guarded pure-GPR spans with local registers and dead flags; matching INLINE_SAFEPOINT driver enables known-scheduler proof; other hooks retain exact fallback')
    p.add_argument('--block-play-min',type=int,default=1,help='with --block-play: blocks shorter than N instructions keep the legacy boundary (smaller code)')
    p.add_argument('--play-lean',action='store_true',help='with --block-play: fold the per-instruction unproved (slow) arm into one noinline per-body helper se_play_legacy64 (docs/SE64-LEANCODE.md); fast path, landing pads and the final instruction are unchanged')
    p.add_argument('--block-play',action='store_true',help='opt-in CODEGEN10 play profile: per-basic-block step accounting, RIP stored only where observable, exact fault recovery (docs/SE64-CODEGEN10.md); excludes --register-spans/--block-observer-guard')
    p.add_argument('--block-locals-min',type=int,default=1,help='with --block-locals: blocks shorter than N instructions keep the legacy boundary')
    p.add_argument('--block-locals',action='store_true',help='opt-in NOSTEP profile (docs/SE64-NOSTEP.md): per-block step accounting AND guest GPRs/flags in C locals, spilled only at block-chain exits, calls and faults; excludes --block-play/--register-spans/--block-observer-guard')
    p.add_argument('--block-locals-targets',help='restrict --block-locals to a pinned JSON root profile (format 1); other body C is unchanged')
    p.add_argument('--block-locals-play-priority',action='store_true',help='with --block-locals-targets: a root that is also a --block-play-targets root keeps its play body and is removed from the locals set instead of aborting (docs/SE64-NOSTEP.md "play priority"); default refuses the overlap')
    p.add_argument('--block-play-targets',help='restrict --block-play to a pinned JSON root profile (format 1); other body C is unchanged; on a root also in --register-span-targets the play body wins')
    p.add_argument('--register-span-targets',help='restrict --register-spans to a pinned JSON root profile; other body C remains byte-identical')
    p.add_argument('--variants',help='comma list of host-perf,host-asan,arm64 (default all)')
    p.add_argument('--host-cc',default='gcc')
    p.add_argument('--arm-cc',default='/sdk/ndk/27.2.12479018/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android33-clang')
    p.add_argument('--softfloat-host-archive',help='optional Berkeley SoftFloat archive, linked once into each HOST bundle DSO')
    p.add_argument('--softfloat-arm-archive',help='optional Berkeley SoftFloat archive, linked once into the ARM64 bundle DSO')
    p.add_argument('--docker-image',default='skyrim-se64-builder:latest',help='isolated compiler container')
    p.add_argument('--jobs',type=int,default=8,help='parallel lift worker processes (1 = historical in-process sequential lift)')
    p.add_argument('--build-jobs',dest='build_jobs',type=int,default=4,help='parallel source compilations inside the build container (task limit: 4)')
    args=p.parse_args()
    if getattr(args,'hwmem_inline',False):args.hwmem=True
    if getattr(args,'hwmem',False):args.managed_identity=True
    build(args)
if __name__=='__main__':main()
