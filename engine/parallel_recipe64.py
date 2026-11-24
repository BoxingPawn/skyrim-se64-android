"""Repair the legacy owned HOST recipe's named parallel-mode forwarding.
No shared supervisor script or active remote run is edited by this transformer.
"""
OLD="if os.environ.get(_k,'').replace('-','').isalnum():"
NEW="if (os.environ.get(_k,'') in ('workers','jobs','workers+jobs','all-v2') if _k=='SE64_PARALLEL_THREADS' else os.environ.get(_k,'').replace('-','').isalnum()):"
MARKER='# SE64 parallel named-mode forwarding\n'
def parallel_continuation_recipe64(script):
    if MARKER in script:
        script=script.replace("in ('workers','jobs','workers+jobs')", "in ('workers','jobs','workers+jobs','all-v2')")
        return epoch_recipe64(script)
    if script.count(OLD)!=1 or 'SE64_PARALLEL_THREADS' not in script:
        raise ValueError('unrecognized named parallel HOST environment recipe')
    return epoch_recipe64(MARKER+script.replace(OLD,NEW,1))

# Only extend the recognized environment loop, never launch or change a slot.
EPOCH_MARKER = '# SE64 quiescent epoch forwarding\n'
def epoch_recipe64(script):
    import ast
    tree = ast.parse(script)
    loops = [n for n in ast.walk(tree) if isinstance(n, ast.For)
             and isinstance(n.target, ast.Name) and n.target.id == '_k'
             and isinstance(n.iter, ast.Tuple)
             and any(isinstance(e, ast.Constant) and e.value in ('SE64_PARALLEL_IMPORTS', 'SE64_PARALLEL_THREADS')
                     for e in n.iter.elts)]
    if len(loops) != 1:
        raise ValueError('unrecognized parallel epoch environment loop')
    loop = loops[0]
    prefix='' if EPOCH_MARKER in script else EPOCH_MARKER
    present={e.value for e in loop.iter.elts if isinstance(e,ast.Constant)}
    missing=[key for key in ('SE64_PARALLEL_EPOCH','SE64_PARALLEL_DISPATCH') if key not in present]
    if not missing:return prefix+script
    lines = script.splitlines(keepends=True)
    end = loop.iter.end_lineno - 1
    at = loop.iter.end_col_offset - 1
    # AST columns are UTF-8 byte offsets; these legacy recipes are ASCII at
    # this recognized tuple, but preserve preceding non-ASCII safely too.
    raw = lines[end].encode('utf-8')
    lines[end] = (raw[:at] + ''.join(', '+repr(key) for key in missing).encode('ascii') + raw[at:]).decode('utf-8')
    return prefix + ''.join(lines)
