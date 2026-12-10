#!/usr/bin/env python3
"""How often the folds that docs/PLAN.md considers for blocks would apply: each candidate pair (two instructions one after the other in memory and in the
stream, the second using the register the first wrote) counted in instruction traces, as a share of every instruction executed. A share is an upper
bound: whether the register and the flags the fold drops are dead afterwards is not looked at.

  zero-extend   MOVEQ #0,Dn then MOVE.B / MOVE.W <ea>,Dn; MOVE.B <ea>,Dn then AND #$FF,Dn (ANDI or AND #imm, word or long)  -> ldrb / ldrh / uxtb
  sign-extend   MOVE.B <ea>,Dn then EXT.W Dn (and EXT.L Dn); MOVE.W <ea>,Dn then EXT.L Dn                                   -> ldrsb / ldrsh
  shift-use     LSL / ASL #n,Dn, or ADD.W / ADD.L Dn,Dn, then an instruction that reads Dn (as an operand or an index)        -> a shifted operand
  mul-add       MULU.W / MULS.W <ea>,Dn then ADD.L Dn,Dm                                                                     -> smlabb / umlal

  .venv/bin/python tools/study/foldstat.py        (the traces in local/traces/ or $TRACES: Kickstart 3.1's boot from tools/amiga/oracle_host.c with
                                                    AM_PCTRACE, Dhrystone from tests/qemu/smoke_dhrystone_trace.c, Tiny BASIC from tests/qemu/trace_tinybasic.c)
  .venv/bin/python tools/study/foldstat.py --board CONSOLE.log [...]
                                                   (the PROFB lines of a Buffee's ESC report, from a bundle built with -DPROFILE=n: the hot blocks with their
                                                    samples and guest code; a block's samples are spread evenly over its instructions, and the shares are of the
                                                    samples in blocks; the commonest pairs follow)
"""

import collections, os, re, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "gen"))
import isa

ROOT = os.path.join(HERE, "..", "..")
T = os.environ.get("TRACES", os.path.join(ROOT, "local", "traces")) + "/"
EMIT, EXT, _ = isa.load()
WORDS = {isa.EXT_I16: 1, isa.EXT_I32: 2, isa.EXT_D8_XAREG: 1, isa.EXT_D16_PC: 1, isa.EXT_D8_XPC: 1, isa.EXT_BDISP: 1}


def length(op):
    e = EXT[op]
    return 2 * (1 + WORDS.get(e >> 4, 0) + WORDS.get(e & 15, 0))


def kickstart_memory():
    roms = [f for f in os.listdir(os.path.join(ROOT, "local", "roms")) if f.startswith("Kickstart3.1")]
    rom = open(os.path.join(ROOT, "local", "roms", roms[0]), "rb").read() if roms else b""
    return {0xF80000: rom}


def image_memory(path_h, load):
    data = bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", open(path_h).read().split("{", 1)[1]))
    return {load: data}


def word(mem, a):
    for base, data in mem.items():
        if base <= a and a + 2 <= base + len(data):
            return data[a - base] << 8 | data[a - base + 1]
    return None


def reads_dn(op, n):
    """Does the instruction read Dn (as its source operand, its destination operand, or an index)? Opcode-level: an index register is in the
    extension word, so a d8(An,Xn) / d8(PC,Xn) operand counts as a possible reader."""
    if EMIT[op] is None:
        return False
    src_mode, src_reg = op >> 3 & 7, op & 7
    if src_mode == 0 and src_reg == n:
        return True
    if (op >> 12) in (8, 9, 0xB, 0xC, 0xD) and op >> 9 & 7 == n:
        return True  # OR SUB CMP AND ADD: the register field is an operand
    if (op >> 12) in (1, 2, 3):
        dm = op >> 6 & 7
        if dm == 6:
            return True
    return src_mode == 6 or (src_mode == 7 and src_reg == 3)


def candidates(a, b, mem, pa):
    """The fold kind of the pair (a then b), or None."""
    n = a & 7
    # zero-extend: MOVEQ #0,Dn ; MOVE.B/W <ea>,Dn
    if a & 0xF1FF == 0x7000:
        d = a >> 9 & 7
        if b & 0xFFC0 in (0x1000 | d << 9, 0x3000 | d << 9) and (b >> 3 & 7, b & 7) != (0, d):
            return "zero-extend"
    # MOVE.B <ea>,Dn ; AND #$FF,Dn
    if a & 0xF1C0 == 0x1000:
        d = a >> 9 & 7
        imm = word(mem, pa + length(a) + 2)
        if b in (0x0240 | d, 0x0280 | d, 0xC07C | d << 9, 0xC0BC | d << 9) and imm is not None:
            if b in (0x0240 | d, 0xC07C | d << 9) and imm == 0x00FF:
                return "zero-extend"
            if b in (0x0280 | d, 0xC0BC | d << 9) and imm == 0 and word(mem, pa + length(a) + 4) == 0x00FF:
                return "zero-extend"
        if b == 0x4880 | d:
            return "sign-extend"
    if a & 0xF1C0 == 0x3000 and b == 0x48C0 | (a >> 9 & 7):
        return "sign-extend"
    # shift-use: LSL/ASL #k,Dn (register form, count in the opcode) or ADD Dn,Dn
    if (a & 0xF138 in (0xE108, 0xE100) and a & 0xC0 != 0xC0) or a & 0xF1F8 in (0xD040, 0xD080) and (a >> 9 & 7) == (a & 7):
        if reads_dn(b, n if a >> 12 == 0xE else a & 7):
            return "shift-use"
    # mul-add: MULU/MULS.W <ea>,Dn ; ADD.L Dn,Dm
    if a & 0xF1C0 in (0xC0C0, 0xC1C0):
        d = a >> 9 & 7
        if b & 0xF1F8 == 0xD080 | 0 and b & 7 == d:
            return "mul-add"
    return None


TRACES = (
    ("Kickstart 3.1 boot", "trace_kick31_boot.bin", ">II", kickstart_memory),
    ("Dhrystone", "trace_dhrystone_b.bin", ">II", lambda: {0x1000: open(T + "trace_dhrystone_code.bin", "rb").read()}),
    ("Tiny BASIC sieve", "trace_tinybasic.bin", "<II", lambda: image_memory(os.path.join(ROOT, "tests", "data", "tinybasic_image.h"), 0x1000)),
)


def board(path):
    """(instructions as (pc, op, weight), pairs as (pc_a, a, b, weight), memory) from the PROFB lines of a console log."""
    insns, pairs, mem = [], [], {}
    for line in open(path, errors="replace"):
        f = line.split()
        if len(f) < 4 or f[0] != "PROFB":
            continue
        g, n, words = int(f[1], 16), int(f[2]), [int(x, 16) for x in f[3:]]
        mem[g] = b"".join(w.to_bytes(2, "big") for w in words)
        seq, k = [], 0
        while k < len(words):
            op = words[k]
            seq.append((g + 2 * k, op))
            k += length(op) // 2
        for pc, op in seq:
            insns.append((pc, op, n / len(seq)))
        for (pa, a), (_, b) in zip(seq, seq[1:]):
            pairs.append((pa, a, b, n / len(seq)))
    return insns, pairs, mem


def board_main(paths):
    import pairstat

    kinds = ("zero-extend", "sign-extend", "shift-use", "mul-add")
    print("%-28s %8s" % ("board log", "samples") + "".join("%13s" % k for k in kinds))
    for path in paths:
        insns, pairs, mem = board(path)
        total = sum(w for _, _, w in insns)
        cnt = collections.Counter()
        census = collections.Counter()
        for pa, a, b, w in pairs:
            k = candidates(a, b, mem, pa)
            if k:
                cnt[k] += w
            census[(pairstat.klass(a)[0], pairstat.klass(b)[0])] += w
        print("%-28s %8d" % (os.path.basename(path)[:28], total) + "".join("%12.2f%%" % (100.0 * cnt[k] / total if total else 0) for k in kinds))
        for (x, y), w in census.most_common(15):
            print("   %5.2f%%  %-28s ; %s" % (100.0 * w / total, x, y))


def main():
    if sys.argv[1:2] == ["--board"]:
        return board_main(sys.argv[2:])
    kinds = ("zero-extend", "sign-extend", "shift-use", "mul-add")
    print("%-20s %10s" % ("trace", "instr") + "".join("%13s" % k for k in kinds))
    for name, fn, fmt, memf in TRACES:
        if not os.path.exists(T + fn):
            continue
        t = open(T + fn, "rb").read()
        ents = [struct.unpack_from(fmt, t, o) for o in range(0, len(t) - 7, 8)]
        mem = memf()
        cnt = collections.Counter()
        for (pa, a), (pb, b) in zip(ents, ents[1:]):
            a &= 0xFFFF
            b &= 0xFFFF
            if pb != pa + length(a):
                continue
            k = candidates(a, b, mem, pa)
            if k:
                cnt[k] += 1
        print("%-20s %10d" % (name, len(ents)) + "".join("%12.2f%%" % (100.0 * cnt[k] / len(ents)) for k in kinds))


if __name__ == "__main__":
    main()
