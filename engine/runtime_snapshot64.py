"""Stage the opt-in scheduler declaration with standalone HOST body snapshots.

Only patches an owned copy of the coordinator. Never edits the live coordinator
or its cache. The scheduler header is hashed with the body cache key; changed
turn definitions cannot silently reuse a DSO built with another declaration.
"""
import ast

_HEADERS = "self.headers={n:(Path(base)/n).read_bytes()for n in ['runtime.h','body_abi64.h']}"
_HEADERS_NEW = "self.headers={n:(Path(base)/n).read_bytes()for n in ['runtime.h','body_abi64.h','execution_state64.h']}"
_KEY = "  if extra:key_parts.append([(h,(out/h).read_text()) for h in extra])"
_KEY_NEW = "  key_parts.append(('execution_state64.h',self.headers['execution_state64.h'].decode()))\n" + _KEY
_INDEX = "('runtime.h','body_abi64.h','local-indirect-targets.json')"
_INDEX_NEW = "('runtime.h','body_abi64.h','execution_state64.h','local-indirect-targets.json')"


def scheduler_snapshot_recipe64(script):
    """Add the explicit opt-in include closure and its cache/index identities."""
    ast.parse(script)
    pairs = ((_HEADERS, _HEADERS_NEW), (_KEY, _KEY_NEW), (_INDEX, _INDEX_NEW))
    if all(script.count(new) == 1 for old, new in pairs):
        return script
    for old, new in pairs:
        if script.count(old) != 1 or new in script:
            raise ValueError('unrecognized HOST scheduler snapshot anchor: ' + old)
        script = script.replace(old, new, 1)
    ast.parse(script)
    return script


if __name__ == '__main__':
    import argparse
    from pathlib import Path
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('coordinator', type=Path)
    p.add_argument('output', type=Path)
    a = p.parse_args()
    if a.coordinator.resolve() == a.output.resolve():
        p.error('write an owned staging copy; live coordinator is read-only')
    a.output.write_text(scheduler_snapshot_recipe64(a.coordinator.read_text()))
