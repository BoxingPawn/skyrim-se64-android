"""Explicit HOST launch profiles and strict adapters for private supervisor recipes.

No guest/source/runtime edits. Defaults remain unchanged without SE64_PROFILE.
"""
import argparse
import ast
import os
from pathlib import Path
import shlex
import shutil
import tempfile
from driver_exports64 import host_recipe64

FAST_HOST = {
    'SE64_CS_RETAIN_TURN': '1', 'LP_NUM_THREADS': '1',
    'SE64_DRIVER_FAST': '1', 'SE64_BODY_FAST': '1',
    'SE64_TURN_QUANTUM': '262144', 'SE64_QUIET_D3D11': '1',
    'SE64_BODY_DIAGNOSTIC': '1', 'SE64_HEADLESS_WINDOW': '1',
    'SE64_BODY_PREFETCH': '4', 'SE64_BODY_PREWARM_WORKERS': '4',
    'SE64_HOST_VULKAN': 'auto',
}
FORWARD_KEYS = ('SE64_PROFILE', 'SE64_CS_RETAIN_TURN', 'SE64_REGION_INDEX',
                'LP_NUM_THREADS', 'SE64_CONTENTION', 'SE64_BODY_LOOKUP_LOCKED',
                'SE64_LPI_PROFILE', 'SE64_BODY_BUNDLE_STRICT',
                'SE64_FAST_FILE_READS', 'SE64_FILE_FAST_DROP_PAGES', 'SE64_D3D11_MMAP_UPLOADS',
                'SE64_HOST_INLINE_MEMORY', 'SE64_CARTDISMOUNT_DIAG', 'SE64_CARTPOSE_DIAG', 'SE64_SPINWAIT_YIELD', 'SE64_D3D11_CAPTURE_GEOMETRY',
                'SE64_FN_CAPTURE', 'SE64_FN_CAPTURE_PER', 'SE64_FN_CAPTURE_PAGES', 'SE64_FN_CAPTURE_DEPTH', 'SE64_FN_CAPTURE_BUDGET')
NATIVE_KEYS = FORWARD_KEYS[1:]


def resolve_environment64(env):
    """Explicit per-variable settings, including 0, take priority over defaults."""
    result = dict(env)
    profile = result.get('SE64_PROFILE', '')
    if profile not in ('', 'fast-host'):
        raise ValueError('unknown SE64_PROFILE: '+profile)
    if profile:
        defaults = dict(FAST_HOST)
        # LP1 helped the measured two-CPU initializer, but the full eight-CPU
        # load is dominated by software rendering. Honor declared slot caps.
        budget = result.get('SE64_DRIVER_CPUS', '2')
        cap = result.get('SE64_REMOTE_SLOT_CPUS', budget)
        for name, value in (('SE64_DRIVER_CPUS', budget), ('SE64_REMOTE_SLOT_CPUS', cap)):
            if not value.isascii() or not value.isdigit() or not 1 <= int(value) <= 128:
                raise ValueError(name+' must be an integer in 1..128')
        if min(int(budget), int(cap)) >= 8:
            defaults['LP_NUM_THREADS'] = '4'
        for key, value in defaults.items():
            result.setdefault(key, value)
    if 'SE64_FAST_FILE_READS' in result and result['SE64_FAST_FILE_READS'] != '1':
        raise ValueError('SE64_FAST_FILE_READS is presence-based; use 1 or omit it')
    if 'SE64_SPINWAIT_YIELD' in result and result['SE64_SPINWAIT_YIELD'] != 'pause-v1':
        raise ValueError('SE64_SPINWAIT_YIELD must be pause-v1 or omitted')
    for key in ('SE64_CS_RETAIN_TURN', 'SE64_REGION_INDEX', 'SE64_BODY_BUNDLE_STRICT',
                'SE64_FILE_FAST_DROP_PAGES', 'SE64_D3D11_MMAP_UPLOADS', 'SE64_HOST_INLINE_MEMORY', 'SE64_CARTDISMOUNT_DIAG', 'SE64_CARTPOSE_DIAG', 'SE64_D3D11_CAPTURE_GEOMETRY'):
        if key in result and result[key] not in ('0', '1'):
            raise ValueError(key+' must be 0 or 1')
    if 'SE64_FN_CAPTURE' in result:
        value = result['SE64_FN_CAPTURE']
        if value in ('', '1') or any(ch.isspace() or ch in '=\'"$;:' for ch in value):
            raise ValueError('SE64_FN_CAPTURE must be 0, none, all or a path token')
    for key in ('SE64_FN_CAPTURE_PER', 'SE64_FN_CAPTURE_PAGES', 'SE64_FN_CAPTURE_DEPTH'):
        if key in result:
            value = result[key]
            if not value.isascii() or not value.isdigit() or not 1 <= int(value) <= 1 << 30:
                raise ValueError(key+' must be an integer in 1..2^30')
    if 'SE64_FN_CAPTURE_BUDGET' in result:
        value = result['SE64_FN_CAPTURE_BUDGET']
        if not value.isascii() or not value.isdigit() or int(value) > 1 << 42:
            raise ValueError('SE64_FN_CAPTURE_BUDGET must be an integer in 0..2^42')
    if 'LP_NUM_THREADS' in result:
        value = result['LP_NUM_THREADS']
        if not value.isascii() or not value.isdigit() or not 0 <= int(value) <= 128:
            raise ValueError('LP_NUM_THREADS must be an integer in 0..128')
    if 'SE64_HOST_VULKAN' in result and result['SE64_HOST_VULKAN'] not in ('llvmpipe', 'gpu', 'auto'):
        raise ValueError('SE64_HOST_VULKAN must be llvmpipe, gpu or auto')
    return result


def environment_prelude64(script):
    marker = '# SE64 HOST profile resolution\n'
    if marker in script:
        return script
    prelude = (marker+'from host_profile64 import resolve_environment64\n'
               'os.environ.update(resolve_environment64(os.environ))\n')
    # All supported supervisor Python entrypoints add tools/se64 before this.
    anchor = "sys.path.insert(0,'tools/se64')\n"
    if script.count(anchor) != 1:
        raise ValueError('unrecognized HOST Python import prelude')
    return script.replace(anchor, anchor+prelude, 1)


def native_recipe64(script):
    """Extend the existing numeric-only native command loop, idempotently."""
    tree = ast.parse(script)
    loops = [n for n in ast.walk(tree) if isinstance(n, ast.For)
             and isinstance(n.target, ast.Name) and n.target.id == '_k'
             and isinstance(n.iter, (ast.Tuple, ast.Constant))
             and 'SE64_PERF_S' in ast.get_source_segment(script, n.iter)]
    if len(loops) != 1:
        raise ValueError('unrecognized continuation environment loop')
    node = loops[0].iter
    values = ast.literal_eval(node)
    if isinstance(values, str):
        values = (values,)
    values = tuple(dict.fromkeys((*values, *NATIVE_KEYS)))
    lines = script.splitlines(keepends=True)
    start = sum(map(len, lines[:node.lineno-1]))+node.col_offset
    end = sum(map(len, lines[:node.end_lineno-1]))+node.end_col_offset
    return script[:start]+repr(values)+script[end:]


def continuation_recipe64(script):
    script = environment_prelude64(script)
    marker = "'-e','SE64_DRIVER_FAST'"
    extra = "'-e','SE64_DRIVER_FAST','-e','SE64_REGION_INDEX'"
    if "'-e','SE64_REGION_INDEX'" not in script:
        if script.count(marker) != 1:
            raise ValueError('unrecognized continuation build environment')
        script = script.replace(marker, extra, 1)
    # Build-time only. Never retrofit a flag into a loaded module or claim
    # that the reused immutable AOT object/body bundle was recompiled.
    marker = "'-e','SE64_HOST_INLINE_MEMORY'"
    if marker not in script:
        anchor = "'-e','SE64_DRIVER_FAST'"
        if script.count(anchor) != 1:
            raise ValueError('unrecognized HOST inline-memory build environment')
        script = script.replace(anchor, anchor+','+marker, 1)
    return script


def build_recipe64(script):
    marker = '# SE64 checked region-index build option\n'
    anchor = 'driver_flags="$flags"\n'
    if script.count(anchor) != 1:
        raise ValueError('unrecognized HOST compiler flags')
    hook = (marker+'case "${SE64_REGION_INDEX:-0}" in\n'
            ' 0) ;;\n 1) flags="$flags -DSE64_REGION_INDEX=1" ;;\n'
            ' *) echo "SE64_REGION_INDEX must be 0 or 1" >&2; exit 2 ;;\nesac\n')
    if marker not in script:
        script = script.replace(anchor, hook+anchor, 1)
    # Upgrade the earlier broad experiment only in an idle copied recipe.
    # The generated 38 MB worker and immutable bodies keep their old flags.
    old_hook = ('# SE64 checked HOST inline-memory build option\n'
                'case "${SE64_HOST_INLINE_MEMORY:-0}" in\n'
                ' 0) ;;\n 1) flags="$flags -DSE64_INLINE_MEMORY=1" ;;\n'
                ' *) echo "SE64_HOST_INLINE_MEMORY must be 0 or 1" >&2; exit 2 ;;\nesac\n')
    if old_hook in script:
        script = script.replace(old_hook, '', 1)
    marker = '# SE64 checked driver-only inline-memory build option\n'
    old_compile = 'gcc $flags -I/project/tools/se64/third_party/softfloat/source/include -c child-locale-driver.c -o child-locale-driver.o'
    new_compile = old_compile.replace('gcc $flags ', 'gcc $flags $se64_driver_memory_flags ', 1)
    if marker not in script:
        if script.count(old_compile) != 1:
            raise ValueError('unrecognized HOST driver compile for memory inlining')
        hook = (marker+'se64_driver_memory_flags=\'\'\n'
                'case "${SE64_HOST_INLINE_MEMORY:-0}" in\n'
                ' 0) ;;\n 1) se64_driver_memory_flags="-DSE64_INLINE_MEMORY=1" ;;\n'
                ' *) echo "SE64_HOST_INLINE_MEMORY must be 0 or 1" >&2; exit 2 ;;\nesac\n')
        script = script.replace(anchor, hook+anchor, 1).replace(old_compile,new_compile,1)
    elif script.count(new_compile) != 1:
        raise ValueError('driver-only memory marker without its compile command')
    return script


def driver_cpu_recipe64(script):
    """Remove the hard-coded two-CPU ceiling only for an explicit HOST profile.

    The unchanged Podman adapter still caps this per-container request and the
    shared slice still bounds compilers plus driver together. No live update.
    """
    old="args=['docker','run','-d','--name',container,'--cpus','2',"
    new="args=['docker','run','-d','--name',container,'--cpus',_se64_driver_cpus,"
    if new in script:
        return script
    if script.count(old)!=1:
        raise ValueError('unrecognized driver container CPU argument')
    prelude="""_se64_driver_cpus=os.environ.get('SE64_DRIVER_CPUS','2')
if not _se64_driver_cpus.isascii() or not _se64_driver_cpus.isdigit() or not 1<=int(_se64_driver_cpus)<=128:
 raise ValueError('SE64_DRIVER_CPUS must be an integer in 1..128; remote target caps still apply')
"""
    return script.replace(old,prelude+new,1)


def detached_recipe64(script):
    marker = '# SE64 HOST profile launcher\n'
    if marker in script:
        return script
    anchor = 'set -eu\n'
    if script.count(anchor) != 1 or script.count(' -e SE64_SLOT ') != 1:
        raise ValueError('unrecognized detached HOST launcher')
    script = script.replace(anchor, anchor+marker+
        'se64_profile_env=$(python3 tools/se64/host_profile64.py shell)\n'
        'eval "$se64_profile_env"\n', 1)
    keys = (*FORWARD_KEYS, 'SE64_DRIVER_CPUS', 'SE64_BODY_PREWARM')
    return script.replace(' -e SE64_SLOT ', ' -e SE64_SLOT '+''.join('-e '+k+' ' for k in keys), 1)


def patch_local64(project):
    """Validate every edit first. Never edits a running driver or generated body."""
    fp = Path(project)/'.work/agents/se64-fp64'
    adapters = {'detached-run.sh': detached_recipe64,
                'continue-native-local.py': continuation_recipe64,
                'run-main-body-window.py': lambda s: driver_cpu_recipe64(environment_prelude64(native_recipe64(s))),
                'build-main-local.sh': build_recipe64}
    changes = []
    for name, adapt in adapters.items():
        path = fp/name
        original = path.read_text()
        content = adapt(original)
        # Keep compiler exports under the shared ABI for local installation.
        if name == 'build-main-local.sh':
            content = host_recipe64(content)
        changes.append((path, original, content))
    pending = [(p, old, new) for p, old, new in changes if old != new]
    if pending and not (Path(project)/'tools/se64/host_profile64.py').is_file():
        raise ValueError('merge host_profile64.py into project tools/se64 before installing launchers')
    for path, old, content in pending:
        if path.with_name(path.name+'.pre-fast-host').exists():
            raise ValueError('backup already exists: '+str(path))
        if path.read_text() != old:
            raise ValueError('launcher changed during validation: '+str(path))
    for path, old, content in pending:
        shutil.copy2(path, path.with_name(path.name+'.pre-fast-host'))
        # Readers already holding the old inode can finish safely. Preserve
        # executable bits and never expose a partially written shell recipe.
        temporary = None
        try:
            with tempfile.NamedTemporaryFile(mode='w', dir=path.parent,
                                             prefix=path.name+'.new-', delete=False) as stream:
                temporary = Path(stream.name)
                os.fchmod(stream.fileno(), path.stat().st_mode & 0o777)
                stream.write(content)
                stream.flush()
                os.fsync(stream.fileno())
            os.replace(temporary, path)
        finally:
            if temporary is not None:
                temporary.unlink(missing_ok=True)
    return [str(p) for p, _, _ in changes]



def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('shell', 'patch-local'))
    parser.add_argument('--project', type=Path, default=Path.cwd())
    args = parser.parse_args()
    if args.action == 'shell':
        resolved = resolve_environment64(os.environ)
        keys = set(FAST_HOST) | set(FORWARD_KEYS)
        print('\n'.join('export '+k+'='+shlex.quote(resolved[k]) for k in sorted(keys) if k in resolved))
    else:
        print('\n'.join(patch_local64(args.project)))


if __name__ == '__main__':
    main()
