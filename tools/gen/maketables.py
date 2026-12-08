#!/usr/bin/env python3
"""Writes the static tables (build/tables.s) from the host-side generator: no QEMU run, no dump.

  .venv/bin/python tools/gen/maketables.py > build/tables.s

What it builds, in the layout pjit.h describes (offsets from build/asm_offsets.inc):
  pjit_arena : cpu_t (zero), DT (leader word + interpretive word per opcode), the extension-class table, the
  OT, the per-mask
               MOVEM.L A7 table, the inline table, the cache links (zero)
  pjit_drsr  : the bodies (everything after an emitter's first word), interned and aligned to UNIT_WORDS words
  (16 bytes), padded with UDF.
Only the bodies the opcodes really use are written (not those of rows that a later row overrides).
Branches to runtime routines stay symbolic (`b pjit_goto`); a DT branch into the DRSR is written `b
pjit_drsr+N`; branches within
a body are raw relative words."""

import sys, os, re, struct, collections, bisect

sys.path.insert(0, os.path.dirname(__file__))
from gen import Gen, read_offsets
import abstract, addressed
from arm32 import *
import capstone

PAD, BXLR = 0xE7F000F0, 0xE12FFF1E
USED = [0]  # words of code in the DRSR (without the padding to 64-byte units)
INFLATE = int(os.environ.get("PJIT_INFLATE", "1"))
NOP = 0xE320F000
WHOLE, WHOLE_ONE, BODY = 0x80, 0xC0, 0xA0  # pjit_arena.form | these ((d8,PC,Xn) with 2-word slots): the slot calls the DT entry / copies its one word / has only the body
# 2 ARM words per guest halfword: an opcode's own words in the slot are at most one before a `bl` to its routine, or two with no routine
SLOTW = 2  # ARM words per slot
UNIT_WORDS = SLOTW  # a DRSR unit (DRSR_SHIFT in pjit.h): 8 bytes
# ARM words per DT entry (DR_DT_SHIFT in pjit.h): beside the routine's slot form, the interpreter finds the routine's first words in the entry
DTW = 4
# the DRSR's routines ordered by how often slots call them (the profiles in tools/data), the hottest first; otherwise in opcode order
HOTFIRST = os.environ.get("PJIT_HOTFIRST", "1") == "1"
_m68k = capstone.Cs(capstone.CS_ARCH_M68K, capstone.CS_MODE_M68K_000)


def m68k_text(op):
    """The 68K instruction an opcode is, for the comments (extension words shown as zero)."""
    i = next(_m68k.disasm(op.to_bytes(2, "big") + bytes(10), 0), None)
    return f"{i.mnemonic} {i.op_str}".strip() if i else "(illegal)"


CC = ["eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"]

# ---- the extension-class table and the OT class bits (pjit/ext_table.c, pjit/pjit.c) ----
ext = bytes(
    int(x, 16)
    for x in re.findall(
        r"0x([0-9A-Fa-f]{2})", open("pjit/ext_table.c").read().split("pjit_ext_table[65536] = {")[1]
    )
)
assert len(ext) == 65536
EXT_NONE, EXT_I16, EXT_I32, EXT_D8_XAREG, EXT_D16_PC, EXT_D8_XPC, EXT_BDISP = range(7)
OT_LEN_2, OT_SPECIAL, OT_LEN_4, OT_LEN_6 = 0, 1, 2, 3


def ext_word_count(op):
    e = ext[op]
    src = {EXT_I16: 1, EXT_I32: 2, EXT_D8_XAREG: 1, EXT_D16_PC: 1, EXT_D8_XPC: 1, EXT_BDISP: 1}.get(
        e >> 4 & 15, 0
    )
    dst = {EXT_I16: 1, EXT_I32: 2, EXT_D8_XAREG: 1, EXT_D16_PC: 1, EXT_D8_XPC: 1}.get(e & 15, 0)
    return 1 + src + dst


def ot_class(op):
    s, d = ext[op] >> 4 & 15, ext[op] & 15
    if op & 0xF000 == 0x6000 or op & 0xF0F8 == 0x50C8 or op & 0xFF80 == 0x4E80 or op == 0x4E75:
        return OT_SPECIAL
    if s in (EXT_D8_XAREG, EXT_D16_PC, EXT_D8_XPC) or d in (EXT_D8_XAREG, EXT_D16_PC, EXT_D8_XPC):
        return OT_SPECIAL
    if 1 <= op >> 12 <= 3 and d != EXT_NONE:
        return OT_SPECIAL
    return {1: OT_LEN_2, 2: OT_LEN_4, 3: OT_LEN_6}.get(ext_word_count(op), OT_SPECIAL)


# ---- can an ARM word be copied into a cache slot and run there? ----
def inlinable(w):
    if isinstance(w, tuple) or w >> 28 == 0xF:
        return False
    if w == 0xE320F000:
        return True  # NOP: it only looked non-inlinable because its Rd field reads as r15
    rn, rd, rs, rm = w >> 16 & 15, w >> 12 & 15, w >> 8 & 15, w & 15
    bad = lambda r: r >= 14
    k = w >> 25 & 7
    if k == 0:
        if w & 0x0FFFFFF0 == 0x012FFF10:
            return False
        if w & 0x0FC000F0 == 0x00000090:
            return not (bad(rn) or bad(rd) or bad(rs) or bad(rm))
        if w & 0x0E000090 == 0x00000090:
            return not (bad(rn) or bad(rd) or (not w & 0x00400000 and bad(rm)))
        if w & 0x0F900000 == 0x01000000:
            return not (bad(rd) or bad(rm))
        return not (bad(rn) or bad(rd) or bad(rm) or (w & 0x10 and bad(rs)))
    if k == 1:
        if w & 0x0FB00000 == 0x03000000:
            return not bad(rd)
        return not (bad(rn) or bad(rd))
    if k == 2:
        return not (bad(rn) or bad(rd))
    if k == 3:
        if w & 0x10:
            return not (bad(rd) or bad(rm))
        return not (bad(rn) or bad(rd) or bad(rm))
    return False


# ---- the per-mask MOVEM.L A7 table ----
def movem_table():
    """Per mask over D2-D7 / A2-A6 (packed 0-2047): the routine that saves (half 0: MOVEM.L regs,-(A7)) or
    restores (half 1: MOVEM.L (A7)+,regs)
    exactly those registers, as LDM/STM runs. Entry: a guard that sends a misaligned stack to the generic
    routine.
    """
    out = []
    for half in range(2):
        for idx in range(2048):
            m = ((idx & 0x3F) << 2) | ((idx >> 6) << 10)
            # the guard: an aligned stack (A7 & 2 == 0) lands on the first word of the body in one jump; a
            # stack that is only halfword aligned lands
            # 16 words on, on the generic code with the mask the instruction had (LDM/STM fault on a
            # misaligned address)
            p = [and_(3, 13, ("imm", 2)), add(15, 15, ("reg", 3, "lsl", 5)), nop()]
            aregs = [6 + k for k in range(2, 7) if m & (1 << (8 + k))]  # A(k) = r(6+k)
            if half == 0:
                if aregs:
                    p.append(stm(13, aregs, mode="db", wb=True))
                hi = 7
                while hi >= 2:
                    if not m & (1 << hi):
                        hi -= 1
                        continue
                    lo = hi
                    while lo > 2 and m & (1 << (lo - 1)) and hi - lo + 1 < 3:
                        lo -= 1
                    n = hi - lo + 1
                    off = 64 - 4 * lo
                    if n == 1:
                        p += [ldr(0, 5, -off), str_(0, 13, -4, kind="pre")]
                    else:
                        p += [
                            sub(3, 5, ("imm", off)),
                            ldm(3, list(range(n))),
                            stm(13, list(range(n)), mode="db", wb=True),
                        ]
                    hi = lo - 1
            else:
                lo = 2
                while lo <= 7:
                    if not m & (1 << lo):
                        lo += 1
                        continue
                    hi = lo
                    while hi < 7 and m & (1 << (hi + 1)) and hi - lo + 1 < 3:
                        hi += 1
                    n = hi - lo + 1
                    off = 64 - 4 * lo
                    if n == 1:
                        p += [ldr(0, 13, 4, kind="post"), str_(0, 5, -off)]
                    else:
                        p += [
                            ldm(13, list(range(n)), wb=True),
                            sub(3, 5, ("imm", off)),
                            stm(3, list(range(n))),
                        ]
                    lo = hi + 1
                if aregs:
                    p.append(ldm(13, aregs, wb=True))
            p.append(bx("lr"))
            assert len(p) <= 19, (half, idx, len(p))
            raw = m if half else int("{:016b}".format(m)[::-1], 2)  # -(An) masks are the other way round
            p += [0] * (19 - len(p)) + [
                movw(1, raw),
                sym("movem_sp_restore_generic" if half else "movem_sp_save_generic"),
            ]
            out += p + [0] * (32 - len(p))
    return out


def fold_bits(seq):
    """Bit 0 / bit 1: the leader of this sequence is a load or store whose offset register is the fill prefix's
    r1 / r2 (a plain register offset, no
    shift, P=1, W=0) and that register is not read again afterwards (the leader loads into it, or no later
    word uses it, and no later word is a symbolic
    branch into a runtime routine that might). pjit_fill then turns a constant 16-bit displacement into the
    immediate-offset form of the leader and
    drops the `movw` / `sxth` that built it: `ldr r0,[sp,#16]` in place of three instructions."""
    L = int(seq[0])
    if (L & 0x0E000FF0) == 0x06000000:
        pass  # ldr / str / ldrb / strb [Rn, Rm]
    elif (L & 0x0E400F90) == 0x00000090 and (L & 0x60):
        pass  # ldrh / strh / ldrsb / ldrsh [Rn, Rm]
    else:
        return 0
    if (L & 0x01200000) != 0x01000000:
        return 0  # P = 1 (offset addressing), W = 0
    rm, rd = L & 15, L >> 12 & 15
    if rm not in (1, 2) or (L >> 16 & 15) == rm:
        return 0
    if rm != rd:
        for w in seq[1:]:
            if isinstance(w, tuple):
                return 0
            if rm in (int(w) >> 16 & 15, int(w) >> 12 & 15, int(w) >> 8 & 15, int(w) & 15):
                return 0
    return 1 << (rm - 1)


def build(g, lib=None, collect=None, hot=None):
    drsr, index, first = [], {}, {}
    pad = udf0()
    cur = [0xFFFF]

    def intern(body, raw=False):
        if collect is not None:
            collect.setdefault(tuple(body), set()).add(cur[0])
        if lib is not None and not raw and tuple(body) in lib.map:
            body = lib.map[tuple(body)]
        if lib is not None:
            body = [
                (
                    ("b", "al", "pjit_drsr+%d" % (intern(lib.routines[w[2]], True) * UNIT_WORDS * 4))
                    if isinstance(w, tuple) and w[0] == "REF"
                    else w
                )
                for w in body
            ]
        exp = []
        # ('CALL', 'al', name): a routine the generator named (gen.routines), entered with `add r4,pc,#0 ; b`
        # and left with `bx r4`
        for w in body:
            if isinstance(w, tuple) and w[0] == "CALL":
                exp += [
                    abstract.ADD_R4_PC,
                    ("b", "al", "pjit_drsr+%d" % (intern(g.routines[w[2]], True) * UNIT_WORDS * 4)),
                ]
            else:
                exp.append(w)
        body = exp
        key = tuple(body)
        if key not in index:
            index[key] = len(drsr) // UNIT_WORDS
            first[index[key]] = cur[0]
            USED[0] += len(body)
            drsr.extend(body)
            drsr.extend([pad] * (-len(body) % UNIT_WORDS))
            # PJIT_INFLATE=n: n times the footprint (an experiment: does the size of the tables matter on the
            # board?)
            drsr.extend([pad] * (UNIT_WORDS * (INFLATE - 1)))
        return index[key]

    def dt_entry(head, u):
        """A DT entry of DTW words: `head` (the words the interpreter runs first), then as many of routine u's first words as fit and can run
        anywhere, then `bx lr` if nothing else is left of it, else a branch to the rest of it."""
        words, base = list(head), u * UNIT_WORDS
        k = 0
        while len(words) + k < DTW - 1 and isinstance(drsr[base + k], int) and drsr[base + k] != PAD and inlinable(drsr[base + k]):
            k += 1
        words += drsr[base : base + k]
        rest = drsr[base + k : base + k + 2]
        alone = rest[0] == BXLR and (len(rest) == 1 or rest[1] == PAD)  # nothing but `bx lr` left (DBT's body starts with one and goes on)
        words.append(bx("lr") if alone else ("b", "al", "pjit_drsr+%d" % ((base + k) * 4)))
        return words + [NOP] * (DTW - len(words))

    illegal = intern([bx("lr")])
    dt, ot, fold, form, wholes = [], [], [], [], []
    # Sharing a routine: a sequence of more than three words is split after its first m words (m = 2 or 3)
    # when what follows is the same for at least three opcodes (the
    # first m words name the registers, the tail is the operation). m = 1 is the leader + shared
    # body layout, which stays as it is.
    allseq = [g.generate(op) for op in range(65536)]
    plain = allseq
    allseq = addressed.choose(allseq, [g.generate(op, interp=True) for op in range(65536)])
    rewritten = {op for op in range(65536) if allseq[op] is not plain[op]}  # the interpreter runs these as they are

    def plain_words(ws):
        return all(isinstance(w, int) and inlinable(w) for w in ws)

    for op in range(65536):
        cur[0] = op
        seq, seqi = allseq[op], g.generate(op, interp=True)
        if op in rewritten:
            seqi = seq
        # the compact form (calls into generator routines) when the generator has one; the flat one is what
        # the checks run
        seq_d, seqi_d = getattr(seq, "shared", seq), getattr(seqi, "shared", seqi)
        if EXT_D8_XPC in (ext[op] >> 4 & 15, ext[op] & 15) and seq[-1] == BXLR and list(seqi) == list(seq):
            wholes.append(op)
        assert seq is not None and len(seq) >= 2, f"{op:04X}"
        split = getattr(seq, "split", 0)
        if split > 1:
            split = 1  # the rest of the own words go into the routine (a one-word routine is copied into the slot by the fill)
        if (
            not split
            and not os.environ.get("PJIT_NOAUTOSPLIT")
            and list(seqi) == list(seq)
            and len(seq) == 2
            and seq[-1] == BXLR
            and all(isinstance(w, int) and inlinable(w) for w in seq[:-1])
        ):
            # a sequence of at most three plain words: all of it is the opcode's own code, the routine is a
            # bare `bx lr`
            split = len(seq) - 1
        if split:
            # the target layout: `split` words of the opcode's own code, then a routine shared with the
            # family. The DT entry is [own words, b routine, nop padding] -- the same in
            # both worlds (a split sequence has no interpretive twin); the OT names the routine (the fill
            # copies the own words from the DT and then inlines / `bl`s the routine).
            assert 1 <= split <= 3, f"{op:04X}"
            if list(seqi) != list(seq):
                assert min(getattr(seqi, "split", 0), split) == split and list(seqi[:split]) == list(
                    seq[:split]
                ), f"{op:04X}: the interpretive sequence splits differently"
            assert all(
                isinstance(w, int) and inlinable(w) for w in seq[:split]
            ), f"{op:04X}: an own word that cannot be copied into a slot"
            u = intern(seq[split:])
            ot.append(u << 2 | ot_class(op))
            fold.append(fold_bits(seq) if op not in (0x48E7, 0x4CDF) else 0)
            form.append(split)
            ui = u if list(seqi) == list(seq) else intern(seqi[split:])
            # the terminal word follows the own words directly: the interpreter runs no padding
            dt += dt_entry(seq[:split], ui)
            continue
        form.append(0)
        if seqi[0] != seq[0]:
            seqi = seq  # the leader runs in both worlds: they must agree
        assert not (
            isinstance(seq[0], int) and seq[0] >> 25 & 7 == 5
        ), f"{op:04X}: a relative branch as a leader"
        u = intern(seq_d[1:])
        ot.append(u << 2 | ot_class(op))
        fold.append(fold_bits(seq) if op not in (0x48E7, 0x4CDF) else 0)
        dt += dt_entry([seq[0]], intern(seqi_d[1:]))

    # (d8,PC,Xn) with 2-word slots: the address (movw ; movt ; the index) takes the extension word's slot and a word of the opcode's, which leaves no
    # room for the opcode's own words: the slot calls its DT entry, which runs the whole sequence (the same in both worlds), or copies the entry's word
    # when it is one word and `bx lr`.
    for op in wholes:
        e = dt[op * DTW : op * DTW + 2]
        one = e[1] == BXLR and isinstance(e[0], int) and inlinable(e[0]) and e[0] >> 24 & 15 != 15
        form[op] |= WHOLE_ONE if one else WHOLE
        assert not fold[op], f"{op:04X}: a displacement folded into a leader that the slot does not copy"
    # JMP, JSR and MOVEM (d8,PC,Xn), whose sequences are not the interpreter's: the slot is the address and a one-word body, the branch to the
    # core (JSR's and MOVEM's leader is a nop; pjit_goto_r1 is JMP's `mov r0, r1 ; b pjit_goto`)
    for op, core in ((0x4EFB, "pjit_goto_r1"), (0x4EBB, "pjit_d_jsr"), (0x4CBB, "m2r_word"), (0x4CFB, "m2r_long")):
        want = [mov(0, ("reg", 1)), sym("pjit_goto")] if op == 0x4EFB else [NOP, sym(core)]
        assert op not in wholes and not fold[op] and list(allseq[op]) == want, f"{op:04X}"
        ot[op] = intern([sym(core)]) << 2 | ot_class(op)
        form[op] = BODY

    if hot is not None:
        drsr[:] = hot_first(hot, dt, ot, drsr, first)

    def inline_table(table):
        inl = []
        for op in range(65536):
            e = drsr[(table[op] >> 2) * UNIT_WORDS :][:16]
            v = 0
            for k in range(16):
                if k < len(e) and e[k] == BXLR:
                    v = k + 1
                    break
                if k >= len(e) or not inlinable(e[k]):
                    break
            inl.append(v)
        return inl

    return dt, ot, drsr, inline_table(ot), first, fold, form


def hot_first(wt, dt, ot, drsr, first):
    """The DRSR with the routines reordered, the hottest first, and every reference to a unit renumbered (the OT entries, the symbolic
    branches of the DT and of the routines, first). A routine's weight is the profile weight of the opcodes whose slots
    call it (a body the fill copies into the slot is not called), plus that of the routines that branch to it; routines nobody calls keep their
    order after the others. A routine is a unit that some reference names, up to the next such unit: the words inside it move together, so its
    own relative branches stay right."""
    unit = UNIT_WORDS * 4
    sym = re.compile(r"pjit_drsr\+(\d+)$")
    starts = sorted(first)
    end = {u: (starts[k + 1] if k + 1 < len(starts) else len(drsr) // UNIT_WORDS) for k, u in enumerate(starts)}
    w = collections.Counter()
    for op in range(65536):
        u = ot[op] >> 2
        e = drsr[u * UNIT_WORDS : end[u] * UNIT_WORDS]
        n = next((k for k, x in enumerate(e[:16]) if x == BXLR or not inlinable(x)), None)
        copied = n is not None and e[n] == BXLR and n <= ext_word_count(op) * (SLOTW - 1)  # the span's words after the leader, roughly
        if not copied:
            w[u] += wt.get(op, 0)
    for u in reversed(starts):  # a routine's callees were interned before it: they have lower numbers
        for x in drsr[u * UNIT_WORDS : end[u] * UNIT_WORDS]:
            if isinstance(x, tuple) and sym.match(x[2]):
                w[int(sym.match(x[2])[1]) // unit] += w[u]
    order = sorted(starts, key=lambda u: (-w[u], u) if w[u] else (1, u))
    new, nd = {}, []
    for u in order:
        new[u] = len(nd) // UNIT_WORDS
        nd += drsr[u * UNIT_WORDS : end[u] * UNIT_WORDS]

    def fix(x):  # a branch to a routine, or into one (a DT entry that holds the routine's first words)
        if isinstance(x, tuple) and sym.match(x[2]):
            old = int(sym.match(x[2])[1])
            u = starts[bisect.bisect_right(starts, old // unit) - 1]
            assert old % 4 == 0 and u <= old // unit < end[u], x
            return (x[0], x[1], "pjit_drsr+%d" % (new[u] * unit + old - u * unit))
        return x

    nd = [fix(x) for x in nd]
    dt[:] = [fix(x) for x in dt]
    ot[:] = [new[e >> 2] << 2 | e & 3 for e in ot]
    old = dict(first)
    first.clear()
    first.update({new[u]: v for u, v in old.items() if u in new})
    return nd


def text(words, out, plain=False, notes=None):
    """Assembly lines for a word list: an instruction with text as itself, a symbolic branch as `b name`, a bare
    word as `.word`.
    plain=True writes every word as `.word` (the cross-check variant, `make check-asm`); notes maps a word
    index to a comment line.
    """
    buf = []

    def flush():
        nonlocal buf
        for i in range(0, len(buf), 8):
            out.append("\t.word\t" + ",".join("0x%08X" % x for x in buf[i : i + 8]))
        buf = []

    for i, w in enumerate(words):
        if notes and not plain and i in notes:
            flush()
            out.append("\t@ " + notes[i])
        if isinstance(w, tuple):
            flush()
            out.append("\t%s%s\t%s" % (w[0], "" if w[1] == "al" else w[1], w[2]))
        elif not plain and getattr(w, "text", None):
            flush()
            out.append("\t" + w.text)
        else:
            buf.append(int(w))
    flush()


def text_bytes(vals, unit, out):
    fmt, step = {1: (".byte", 16), 2: (".hword", 8)}[unit]
    for i in range(0, len(vals), step):
        out.append("\t%s\t%s" % (fmt, ",".join(str(v) for v in vals[i : i + step])))


def main():
    offs = read_offsets()
    g = Gen(offs)
    plain = "--words" in sys.argv  # every word as .word: the variant `as` is checked against
    memo = {}
    gen0 = g.generate

    def memo_gen(op, interp=False):
        k = (op, interp)
        if k not in memo:
            memo[k] = gen0(op, interp=interp)
        return memo[k]

    g.generate = memo_gen
    lib = None
    if not os.environ.get("PJIT_NOABSTRACT"):
        users = {}
        build(g, collect=users)
        import weights

        profs = weights.profiles()
        # the budget: the share of the weighted executed instructions that may pay the extra branch
        # (abstract.py: 0.003 is the knee)
        eps = os.environ.get("PJIT_EPS", "0.003")
        chosen, cum, ops = abstract.budget_eligible(users, weights.combined(profs), float(eps))
        sys.stderr.write(
            "maketables: budget %s: %d bodies eligible; share of executed instructions affected: %s\n"
            % (
                eps,
                len(chosen),
                "  ".join("%s %.3f%%" % (n, 100 * sum(h.get(op, 0) for op in ops)) for n, h in profs.items()),
            )
        )
        lib = abstract.analyse(
            users,
            chosen,
            log=(lambda m: sys.stderr.write(m + "\n")) if os.environ.get("PJIT_STATS") else None,
        )
        # a rewritten body must expand to exactly the original
        for key, nb in lib.map.items():
            assert [int(w) if not isinstance(w, tuple) else w for w in abstract.expand(nb, lib)] == [
                int(w) if not isinstance(w, tuple) else w for w in key
            ]
        sys.stderr.write(
            "maketables: abstraction saves about %d words (%d bodies rewritten, %d routines)\n"
            % (lib.saved, len(lib.map), len(lib.routines))
        )
    USED[0] = 0
    hot = None
    if HOTFIRST:
        import weights

        hot = weights.combined(weights.profiles())
    dt, ot, drsr, inl, first, fold, form = build(g, lib=lib, hot=hot)
    if os.environ.get("PJIT_STATS"):  # which families own the DRSR: words of code per emitter, bodies, users
        pad = udf0()
        users = collections.Counter(w >> 2 for w in ot)
        starts = sorted(first)
        fam = collections.defaultdict(lambda: [0, 0, 0])
        for k, u in enumerate(starts):
            end = (starts[k + 1] if k + 1 < len(starts) else len(drsr) // UNIT_WORDS) * UNIT_WORDS
            body = drsr[u * UNIT_WORDS : end]
            while body and body[-1] == pad:
                body = body[:-1]
            f = fam[(g.winner[first[u]] or "illegal")[5:]]
            f[0] += len(body)
            f[1] += 1
            f[2] += users[u]
        tot = [0, 0]
        for name, (w, n, us) in sorted(fam.items(), key=lambda kv: -kv[1][0])[:45]:
            sys.stderr.write("%-22s %6d words %5d bodies %6d users\n" % (name, w, n, us))
        sys.stderr.write("total %d words\n" % sum(v[0] for v in fam.values()))
    cpu = offs["CPU_SIZE"]
    off = {
        "dt": cpu,
        "ext": cpu + offs["ARENA_EXT"],
        "ot": cpu + offs["ARENA_OT"],
        "movem": cpu + offs["ARENA_MOVEM"],
        "inl": cpu + offs["ARENA_INL"],
        "links": cpu + offs["ARENA_LINKS"],
        "fold": cpu + offs["ARENA_FOLD"],
        "form": cpu + offs["ARENA_FORM"],
    }
    assert off["ext"] - off["dt"] == 4 * DTW * 65536 == 4 * len(dt)
    out = []

    def at(k, what):
        out.append(
            f'\t.if (. - pjit_arena) != {off[k]}\n\t.error "{what} is not at arena offset {off[k]}"\n\t.endif'
        )

    out.append("@ Generated by tools/gen/maketables.py (the host-side generator): do not edit.")
    out.append(
        '\t.syntax unified\n\t.arm\n\t.section .data.pjit_arena,"aw",%progbits\n\t.balign 64\n\t.global pjit_arena\n\t.type pjit_arena, %object\npjit_arena:'
    )
    out.append(f"\t.skip\t{off['dt']}\t\t@ cpu_t: zero (pjit_cache_init fills it in)")
    at("dt", "dt")
    text(
        dt,
        out,
        plain,
        {DTW * op: f"{op:04X}  {m68k_text(op)}   [{(g.winner[op] or 'illegal')[5:]}]" for op in range(65536)},
    )
    at("ext", "ext")
    text_bytes(list(ext), 1, out)
    at("ot", "ot")
    text_bytes(ot, 2, out)
    at("movem", "movem")
    text(movem_table(), out, plain)
    at("inl", "inl")
    text_bytes(inl, 1, out)
    at("links", "links")
    out.append(f"\t.skip\t{off['fold'] - off['links']}\t\t@ links: zero")
    at("fold", "fold")
    text_bytes(fold, 1, out)
    at("form", "form")
    text_bytes(form, 1, out)
    assert offs["ARENA_SIZE"] == off["form"] + 65536
    out.append("\t.size pjit_arena, . - pjit_arena")
    out.append(
        '\n\t.section .data.pjit_drsr,"aw",%progbits\n\t.balign 64\n\t.global pjit_drsr\n\t.type pjit_drsr, %object\npjit_drsr:'
    )
    text(
        drsr,
        out,
        plain,
        {
            u
            * UNIT_WORDS: f"{first[u]:04X}  {m68k_text(first[u])}   [{(g.winner[first[u]] or 'illegal')[5:]}]"
            for u in first
        },
    )
    out.append("\t.size pjit_drsr, . - pjit_drsr")
    assert len(drsr) // UNIT_WORDS <= 1 << 14, "the OT's 14-bit unit index cannot reach the whole DRSR (DRSR_MAX_UNITS)"
    print("\n".join(out))
    sys.stderr.write(
        "maketables: %d DRSR bytes (%d units), %d distinct bodies; %d bytes of code, %.0f%% padding\n"
        % (
            len(drsr) * 4,
            len(drsr) // UNIT_WORDS,
            len(set(map(lambda i: i, ot))),
            USED[0] * 4,
            100 - 100 * USED[0] * 4 / (len(drsr) * 4),
        )
    )


if __name__ == "__main__":
    main()
