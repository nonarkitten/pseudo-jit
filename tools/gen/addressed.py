"""Addressed and constant forms for 2-word slots: a sequence whose operand is one fixed location (a D register in cpu_t, (An), d16(An) through the prefix's
register) can begin with that location's address in a free register (`sub r1, r5, #D1`, `mov r1, r6`) and do its loads and stores through `[r1]`. The
routine after that first word then no longer names the register, so one routine serves an operation for every data register and every simple address
mode (ADDQ.L #1 is one routine, not one per register): in a 2-word slot the first word is the opcode's own and the rest is shared.

choose() offers each sequence's addressed variants beside the plain one and keeps, per opcode, the one whose routine the most opcodes share."""

import collections, re
from arm32 import add, sub, mov, Insn

BXLR = 0xE12FFF1E


def _retext(w, pattern, repl):
    """The assembly text of a rewritten word, or None (written as `.word`) when the word had none."""
    t = getattr(w, "text", None)
    return re.sub(pattern, repl, t) if t else None


def _mem(w):
    """A single load or store with offset addressing (P = 1, W = 0): (base, location, rebuild) or None. location is ('imm', off) or ('reg', Rm);
    rebuild(r) is the same access through [r] with no offset."""
    if not isinstance(w, int) or w >> 28 != 0xE:
        return None
    base = w >> 16 & 15
    if (w & 0x0E000000) == 0x04000000:  # word / byte, immediate offset
        if not w >> 24 & 1 or w >> 21 & 1:
            return None
        off = (w & 0xFFF) * (1 if w >> 23 & 1 else -1)
        loc = ("imm", off)
        new = lambda r: (w & ~0x000F0FFF) | 1 << 23 | r << 16
    elif (w & 0x0E000010) == 0x06000000:  # word / byte, register offset
        if not w >> 24 & 1 or w >> 21 & 1 or not w >> 23 & 1 or w & 0xFF0:
            return None
        loc = ("reg", w & 15)
        new = lambda r: (w & ~0x020F0FFF) | 1 << 23 | r << 16
    elif (w & 0x0E000090) == 0x00000090 and w & 0x60:  # halfword / signed byte / signed halfword
        if not w >> 24 & 1 or w >> 21 & 1:
            return None
        if w >> 22 & 1:
            off = ((w >> 8 & 15) << 4 | (w & 15)) * (1 if w >> 23 & 1 else -1)
            loc = ("imm", off)
        else:
            if not w >> 23 & 1 or w & 0xF00:
                return None
            loc = ("reg", w & 15)
        new = lambda r: (w & ~0x000F0F0F) | 1 << 23 | 1 << 22 | r << 16
    else:
        return None

    def rebuild(r):
        i = Insn(new(r))
        i.text = _retext(w, r"\[[^\]]*\]", f"[r{r}]")
        return i

    return base, loc, rebuild


def _regs(w):
    """The registers a word may read or write (a superset), or None when it cannot be told (a branch, a block transfer, a symbolic word)."""
    if not isinstance(w, int) or isinstance(w, tuple):
        return None
    w = int(w)
    k = w >> 25 & 7
    if k in (4, 5) or w >> 28 == 0xF:
        return None
    if k == 1 and (w & 0x01900000) != 0x01000000:  # data processing with an immediate: Rn, Rd
        return {w >> 16 & 15, w >> 12 & 15}
    if k == 2:  # load / store, immediate offset
        return {w >> 16 & 15, w >> 12 & 15}
    return {w >> 16 & 15, w >> 12 & 15, w >> 8 & 15, w & 15}


# data-processing opcodes whose carry does not come from the second operand's shifter: an immediate can be replaced by a register holding it
_ARITH = {0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0xA, 0xB}  # sub rsb add adc sbc rsc cmp cmn


def _const(w):
    """A data-processing word with an immediate (a constant operand or a shift count) that a register can hold instead, with the same result and
    flags: (imm12, rebuild) or None.
    rebuild(r) is the word with register r as its second operand. A logical operation qualifies only with an unrotated immediate (a rotated
    one sets C from its bit 31, a plain register leaves C alone)."""
    if not isinstance(w, int) or w >> 28 != 0xE:
        return None
    opc, rd, rn = w >> 21 & 15, w >> 12 & 15, w >> 16 & 15
    if (w & 0x0E000010) == 0 and w >> 7 & 31 and (w & 0x01900000) != 0x01000000 and 15 not in (rd, rn, w & 15):
        # a shift by an immediate count 1-31 (data processing, not a misc / multiply word): by a register the result and the carry are the same

        def reshift(r):
            i = Insn((w & ~0xF80) | r << 8 | 0x10)
            i.text = _retext(w, r"#(0x)?[0-9a-fA-F]+\s*$", f"r{r}")
            return i

        return w >> 7 & 31, reshift
    if (w & 0x0E000000) != 0x02000000:
        return None
    if 15 in (rd, rn) or (opc not in _ARITH and w >> 8 & 15) or opc in (0xD, 0xF):  # mov / mvn: the constant is the whole result
        return None

    def rebuild(r):
        i = Insn((w & ~0x02000FFF) | r)
        i.text = _retext(w, r"#[-0-9a-fA-Fx]+\s*$", f"r{r}")
        return i

    return w & 0xFFF, rebuild


def variants(seq):
    """The variants of a sequence whose first word does what names a register or a constant: lists of words."""
    return _addressed(seq) + _constant(seq)


def _constant(seq):
    """Constant variants: the first word puts an immediate of the sequence in a free register (`mov r2, #c`), the routine reads it from there
    (ADDQ #c to (An)+ is one routine for every c, LSR #c one for every count)."""
    words = list(seq)
    if not words or words[-1] != BXLR or any(isinstance(w, tuple) for w in words):
        return []
    regs = [_regs(w) for w in words[:-1]]
    if any(r is None for r in regs):
        return []
    out = []
    for k, w in enumerate(words[:-1]):
        c = _const(w)
        if c is None:
            continue
        for r in (2, 1):
            if any(r in x for x in regs):
                continue
            lead = Insn(0xE3A00000 | r << 12 | c[0])
            lead.text = f"mov\tr{r}, #{c[0] & 0xFF:#x}" + (f", {(c[0] >> 8) * 2}" if c[0] >> 8 else "")
            out.append([lead] + words[:k] + [c[1](r)] + words[k + 1 : -1] + [BXLR])
            break
    return out


def _addressed(seq):
    """The addressed variants of a sequence: lists of words whose first word forms the address."""
    words = list(seq)
    if not words or words[-1] != BXLR or any(isinstance(w, tuple) for w in words):
        return []
    regs = [_regs(w) for w in words[:-1]]
    if any(r is None for r in regs):
        return []
    mems = {}
    for k, w in enumerate(words[:-1]):
        m = _mem(w)
        if m is not None and m[0] >= 5:
            mems.setdefault((m[0], m[1]), []).append(k)
    out = []
    for (base, loc), ks in mems.items():
        others = [r for k, r in enumerate(regs) if k not in ks]
        if base != 5 and any(base in r for r in others):
            continue  # the base register changes (or is used otherwise): its address is not fixed
        for r in (1, 2):
            if any(r in x for x in regs):
                continue
            if loc[0] == "reg" and loc[1] == r:
                continue
            if loc[0] == "imm":
                off = loc[1]
                lead = mov(r, ("reg", base)) if off == 0 else add(r, base, ("imm", off)) if off > 0 else sub(r, base, ("imm", -off))
            else:
                lead = add(r, base, ("reg", loc[1]))
            body = [(_mem(w)[2](r) if k in ks else w) for k, w in enumerate(words[:-1])]
            out.append([lead] + body + [BXLR])
            break
    return out


def choose(allseq, interp):
    """allseq with each long plain sequence replaced by one of its variants (the plain one included), the one whose routine (everything after the first
    word) the most opcodes could share. Only sequences the interpreter runs unchanged are rewritten."""
    cands = {}
    for op, s in enumerate(allseq):
        if (
            s is None
            or getattr(s, "split", 0)
            or hasattr(s, "shared")
            or len(s) <= 3
            or list(interp[op]) != list(s)
        ):
            continue
        v = variants(s)
        if v:
            cands[op] = [list(s)] + v
    count = collections.Counter()
    for op, s in enumerate(allseq):
        if s is None:
            continue
        for v in cands.get(op, [list(s)]):
            count[tuple(v[1:])] += 1
    out = list(allseq)
    for op, vs in cands.items():
        best = max(range(len(vs)), key=lambda i: (count[tuple(vs[i][1:])], -i))
        if best:
            out[op] = vs[best]
    return out
