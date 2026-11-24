"""Reachability gate for scanner-produced code candidates (private, read-only image).

jumptable_scan64.py (and the bundle target merge) accept a candidate address only
when it is a real instruction start inside the CFG that is reachable from its
.pdata function entry.  Two conditions encode that:

  * the candidate decodes as an instruction, and the stream decoded forward from
    it JOINS the reachable stream (a reachable instruction starts exactly there),
    following direct branches and fall-through only;
  * while walking, no decoded instruction STRADDLES a reachable instruction start
    (a mid-instruction displacement tail always does).

Embedded jump-table bytes and data records decode but never join; mid-instruction
bytes usually straddle.  Both false-positive shapes of a linear table scan fail
this gate, while a real switch case block joins within a few instructions.

`decode(address)` must return a capstone x86-64 instruction with detail enabled
(or None when the bytes do not decode there).
"""
from __future__ import annotations

JOIN_LIMIT = 64      # instructions a candidate may decode before it must join
REACH_LIMIT = 1 << 16

_ENDS = ('ret', 'retf', 'retn', 'iretw', 'iretd', 'iretq', 'ud2', 'hlt', 'int3')
_MAX_X86_INSN_SIZE = 15


def _operands(ins):
    ops = getattr(ins, 'operands', None)
    return ops if ops is not None else []


_COND_JUMP_PREFIX = 'j'   # every conditional jump mnemonic starts with 'j' (jmp excluded)

def _is_jump(mnemonic):
    return mnemonic == 'jmp' or (mnemonic.startswith(_COND_JUMP_PREFIX) and len(mnemonic) > 1) \
        or mnemonic in ('loop', 'loope', 'loopne', 'jecxz', 'jrcxz')


def direct_branch(ins):
    """Immediate target of a direct jump (jmp/jcc/loop*), else None."""
    mnemonic = ins.mnemonic.split(' ')[-1]
    if not _is_jump(mnemonic):
        return None
    for op in _operands(ins):
        if getattr(op, 'type', -1) == 2 and op.imm:  # X86_OP_IMM
            return op.imm
    return None


def ends_stream(ins):
    """True when no fall-through edge exists (ret family, ud2, unconditional jmp)."""
    return ins.mnemonic.split(' ')[-1] in _ENDS or ins.mnemonic.split(' ')[-1] == 'jmp'


def reachable_starts(decode, entry, end, limit=REACH_LIMIT):
    """Instruction starts reachable from `entry` inside [entry, end).

    Direct branch targets and fall-throughs are followed; indirect branches,
    calls and returns stay opaque (their targets are not assumed).  Decoding
    stops at the first hole, so embedded data never becomes 'reachable'."""
    starts = set()
    pending = [entry]
    while pending and len(starts) < limit:
        pc = pending.pop()
        if pc in starts or pc < entry or pc >= end:
            continue
        ins = decode(pc)
        if ins is None:
            continue
        starts.add(pc)
        nxt = pc + ins.size
        branch = direct_branch(ins)
        if branch is not None:
            pending.append(branch)
        if not ends_stream(ins) and entry <= nxt < end:
            pending.append(nxt)
    return starts


def instruction_start_reason(decode, candidate, starts, lo, hi, join=JOIN_LIMIT, strong_only=True):
    """None when `candidate` is a valid instruction start joining `starts`.

    Otherwise a short human-readable reason (used verbatim in build reports).
    Any byte inside a reachable instruction is rejected before alternate-stream
    decoding, even if that alternate stream later rejoins the CFG.
    With strong_only (default) only positive evidence of a false positive is
    reported: bytes that do not decode, a stream that STRADDLES a reachable
    instruction, or a stream that runs into a terminator (hlt/ud2/ret/indirect
    jmp) before it joins -- the three shapes embedded table data and
    mid-instruction tails produce.  Weak evidence ('did not join within N
    instructions', 'walk left this .pdata range': long case chains, split
    fragments, leaf functions without unwind info) returns None so no real root
    is pruned on a heuristic."""
    # Check this before accepting pc in starts or decoding from pc. A different
    # CFG path can decode the displacement/immediate bytes of a reachable
    # instruction as an alternate stream that later rejoins the CFG. Such a byte
    # is still not an instruction start in the reachable decode. x86 instructions
    # are at most 15 bytes, so only nearby starts can overlap pc.
    for distance in range(1, _MAX_X86_INSN_SIZE):
        start = candidate - distance
        if start in starts:
            ins = decode(start)
            if ins is not None and ins.size > distance:
                return f'overlaps a reachable instruction at {start:#x} (mid-instruction bytes)'
    pc = candidate
    for _ in range(join):
        if pc in starts:
            return None                      # joined the reachable stream
        ins = decode(pc)
        if ins is None:
            return f'does not decode at {pc:#x}'
        if pc < lo or pc >= hi:
            if strong_only:
                return None                  # split fragment / long jump: not evidence
            return f'outside the enclosing .pdata function at {pc:#x}'
        nxt = pc + ins.size
        for inner in range(pc + 1, nxt):     # straddles a reachable instruction?
            if inner in starts:
                return f'overlaps a reachable instruction at {inner:#x} (mid-instruction bytes)'
        mnemonic = ins.mnemonic.split(' ')[-1]
        if mnemonic == 'jmp':
            branch = direct_branch(ins)
            if branch is None:
                return None                  # tail dispatch to another body: not evidence
            pc = branch
            continue
        if ends_stream(ins):
            if ins.mnemonic.split(' ')[-1] in ('hlt', 'ud2', 'int3'):
                return f'stream ends at {pc:#x} ({ins.mnemonic}) without joining the reachable CFG'
            return None                  # a case block may return/tail-jump on its own
        pc = nxt
    return None if strong_only else f'does not join the reachable CFG within {join} instructions'
