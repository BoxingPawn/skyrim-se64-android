"""Re-emit a pinned immutable CFG without widening its old body boundaries.

Generated original bodies and per-PC diffs are private build products. Comparing
source alone cannot certify helpers in an old object, so post-prefix refresh
also rebinds unchanged instruction helpers to the staged current runtime.
"""
import hashlib
import re
from capstone import x86
from lift import Function, Unsupported

_LABEL = re.compile(r'^L_([0-9a-f]+):\n', re.M)
_BOUNDARY = re.compile(r'L_([0-9a-f]+):\nc->rip=[^\n]+;\nif\(c->error\)return c->error;\n'
                       r'return c->error=SE_TARGET; /\* explicit pre-instruction prefix boundary \*/')


def normalize_cached_statement64(text):
    """Remove presentation/observation only; never erase flag or error writes.

    Static edge helpers are exact forwarding aliases in runtime.h. RET and CALL
    result propagation are deliberately NOT normalized away: they carry the
    current nonlocal-return protocol, beyond an alias or whitespace change.
    """
    text = re.sub(r'se_instruction_observe64\([^;]*\);', '', text)
    text = text.replace('se_call_static(', 'se_call(').replace('se_tail_static(', 'se_tail(')
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return re.sub(r'\s+', '', text)


def relift_cached_cfg64(image, address, body):
    """Use exactly the hash-locked cached instruction graph, including tails.

    Rediscovering from an artificial broad span can absorb a formerly external
    tail target. The immutable labels and emitted outgoing direct tail edges
    are the function boundary here; instruction semantics come from the current
    lifter and unchanged pinned PE, never from old generated statements.
    """
    labels = [int(v, 16) for v in _LABEL.findall(body)]
    if not labels or len(labels) != len(set(labels)) or min(labels) != address:
        raise ValueError('immutable cached labels/stop PCs changed')
    if len(labels) > 8192 or max(labels) - address > 65536:
        raise ValueError('immutable cached body exceeds bounded refresh profile')
    boundary = {int(v, 16) for v in _BOUNDARY.findall(body)}
    if len(boundary) != body.count('/* explicit pre-instruction prefix boundary */'):
        raise ValueError('immutable prefix boundary anchor changed')
    tails = {int(v, 16) for v in re.findall(r'se_tail\(c,UINT64_C\((0x[0-9a-f]+)\)\)', body)}
    # Function's statement/emit APIs use these explicit CFG fields. This avoids
    # speculative decoding outside the immutable graph or changes to lift.py.
    f = Function.__new__(Function)
    f.address = address
    f.instructions = {pc: image.decode(pc) for pc in labels}
    f.calls, f.tails = set(), tails
    f.indirect_calls, f.local_indirect_targets = 0, {}
    f.untranslated, f.prefix_stops = {}, boundary
    occupied = set()
    for pc, ins in sorted(f.instructions.items()):
        interval = set(range(pc, pc + ins.size))
        if occupied & interval:
            raise ValueError('overlapping immutable instruction labels')
        occupied.update(interval)
        if pc in boundary:
            continue
        n = ins.mnemonic.removeprefix('bnd ')
        next_pc = pc + ins.size
        direct = bool(ins.operands and ins.operands[0].type == x86.X86_OP_IMM)
        branch = n == 'jmp' or n.startswith('j') or n in ('loop', 'loope', 'loopne')
        if branch and direct:
            target = ins.operands[0].imm
            if target not in f.instructions and target not in tails:
                raise ValueError('current branch escapes immutable CFG')
        terminal = n in ('ret', 'repz ret', 'jmp', 'int3', 'ud2')
        if not terminal and next_pc not in f.instructions:
            raise ValueError('current fallthrough escapes immutable CFG')
        if n == 'call' and direct:
            f.calls.add(ins.operands[0].imm)
        try:
            f.statement(ins)
        except Unsupported as error:
            f.untranslated[pc] = str(error)
    return f


def compare_cached_statements64(body, emitted, function):
    """Return every changed instruction with a conservative semantic class."""
    old = _LABEL.split(body)
    new = _LABEL.split(emitted)
    if old[1::2] != new[1::2]:
        raise ValueError('current cached CFG differs from immutable instruction labels')
    changes = []
    for k in range(1, len(old), 2):
        before, after = old[k + 1], new[k + 1]
        if before == after:
            continue
        pc = int(old[k], 16)
        semantic = normalize_cached_statement64(before) != normalize_cached_statement64(after)
        classes = []
        if semantic:
            if '/* untranslated instruction */' in before:
                classes.append('supported_old_stop')
            elif function.instructions[pc].mnemonic.startswith('cmov'):
                classes.append('cmov32_zero_extension')
            elif 'return se_ret(c);' in after:
                classes.append('return_prediction_protocol')
            elif 'se_call' in after:
                classes.append('call_result_protocol')
            else:
                if 'SE_ALIGNMENT' in after and 'SE_ALIGNMENT' not in before:
                    classes.append('packed_memory_alignment')
                if 'c->mxcsr=m;' in after and 'c->mxcsr=m;' not in before:
                    classes.append('packed_fp_status_rollback')
                if not classes:
                    # A future lifter change is refreshed conservatively and
                    # visible in the audit; never silently label it cosmetic.
                    classes.append('unclassified_semantic')
        else:
            classes.append('presentation_observation_or_forwarding_alias')
        changes.append({'pc': hex(pc), 'mnemonic': function.instructions[pc].mnemonic,
                        'classes': classes, 'semantic': semantic,
                        'old_sha256': hashlib.sha256(before.encode()).hexdigest(),
                        'new_sha256': hashlib.sha256(after.encode()).hexdigest()})
    return changes
