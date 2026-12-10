#!/usr/bin/env python3
"""Which opcode words are legal on a 68000, as tools/gen/isa.py says, against two independent decoders.

  * The oracle (golden/mcl68k.c, run by tools/gen/check/oracle_legal.c): every word it takes as illegal, line A or line F, isa.py must say the same of. The
    oracle executes many words a 68000 rejects (MOVE.B A0,D0, an immediate as a destination), so it cannot vouch for the other direction.
  * Capstone's 68000 decoder, for both directions, except where it is wrong: it decodes the 68020's bit fields and CAS2 in 68000 mode, and takes a
    branch with the 8-bit displacement $FF (on a 68000 a displacement of -1, not the 68020's long form) for data.
  Both decoders take NF_ID and NF_CALL ($7300, $7301, pjit/natfeat.c) as illegal, as a 68000 does; they are PJIT's own.

  .venv/bin/python tools/gen/check/legal_test.py ORACLE_LEGAL_BINARY"""

import os, subprocess, sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import capstone
import isa

TRAPS = {"emit_ILLEGAL": 4, "emit_ALINE": 10, "emit_FLINE": 11}
NATFEATS = (0x7300, 0x7301)
emit = isa.load()[0]
bad = []

out = subprocess.run([sys.argv[1]], capture_output=True, text=True, check=True).stdout.splitlines()
for line in out:
    op, vec = (int(x, 16) for x in line.split())
    if op in NATFEATS:
        continue
    want = TRAPS.get(emit[op], 4 if emit[op] is None else None)
    if want != vec:
        bad.append("%04X: the oracle takes vector %d, isa.py has %s" % (op, vec, emit[op]))


def capstone_wrong(op):
    return op & 0xF8C0 == 0xE8C0 or op in (0x0CFC, 0x0EFC) or (op >> 12 == 6 and op & 0xFF == 0xFF)


md = capstone.Cs(capstone.CS_ARCH_M68K, capstone.CS_MODE_BIG_ENDIAN | capstone.CS_MODE_M68K_000)
for op in range(65536):
    if op >> 12 in (0xA, 0xF) or capstone_wrong(op) or op in NATFEATS:
        continue
    i = next(md.disasm(op.to_bytes(2, "big") + bytes(10), 0), None)
    theirs = i is not None and i.mnemonic not in ("illegal", "dc.w")
    ours = emit[op] not in (None, "emit_ILLEGAL")
    if theirs != ours:
        bad.append("%04X: Capstone %s, isa.py %s" % (op, i.mnemonic if theirs else "illegal", emit[op] or "illegal"))

for b in bad[:40]:
    print(b)
print("legal_test: %d oracle traps, %d disagreements" % (len(out), len(bad)))
sys.exit(1 if bad else 0)
