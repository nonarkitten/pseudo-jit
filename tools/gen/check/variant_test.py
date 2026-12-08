#!/usr/bin/env python3
"""The 2-word tables' variants (tools/gen/addressed.py) against the sequences they replace: every opcode whose sequence choose() rewrote runs both
under Unicorn on the same random states (registers, flags, X, a memory area the address registers and the prefix values point into) and must
leave the same D and A registers, flags and memory. A variant is a rewriting of ARM words, so this needs no 68000 oracle: what the plain sequence
does is checked against it by sim_test.py.

    .venv/bin/python tools/gen/check/variant_test.py [states per opcode]
"""

import sys, os, random

sys.path.insert(0, os.path.dirname(__file__))
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), p) for p in ("..", "../..")]
from gen import Gen, read_offsets
from sim import Sim
from unicorn import UcError
import addressed

AREA, AREA_LEN = 0x4000, 0x1000


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 8
    g = Gen(read_offsets())
    plain = [g.generate(op) for op in range(65536)]
    chosen = addressed.choose(plain, [g.generate(op, interp=True) for op in range(65536)])
    ops = [op for op in range(65536) if chosen[op] is not plain[op]]
    sim = Sim(read_offsets())
    rng = random.Random(68000)
    bad = run = 0
    for op in ops:
        p, v = [int(w) for w in plain[op]], [int(w) for w in chosen[op]]
        for _ in range(n):
            d = [rng.choice((0, 1, 0x7F, 0x80, 0x7FFF, 0x8000, 0xFFFFFFFF)) if rng.random() < 0.3 else rng.getrandbits(32) for _ in range(8)]
            a = [AREA + 0x400 + 4 * rng.randrange(0x200) for _ in range(8)]
            r1, r2 = (rng.choice((4 * rng.randrange(-32, 32), AREA + 4 * rng.randrange(0x400))) for _ in range(2))
            ccr, area = rng.getrandbits(5), bytes(rng.getrandbits(8) for _ in range(AREA_LEN))
            try:
                want = sim.run(p, d, a, ccr, area=area, r1=r1 & 0xFFFFFFFF, r2=r2 & 0xFFFFFFFF)
            except UcError:
                continue  # the state is outside what the plain sequence can run: not a case
            try:
                got = sim.run(v, d, a, ccr, area=area, r1=r1 & 0xFFFFFFFF, r2=r2 & 0xFFFFFFFF)
            except UcError as e:
                got = str(e)
            run += 1
            if got != want:
                bad += 1
                if bad <= 10:
                    print(f"{op:04X}: the variant differs\n  plain   {[getattr(w, 'text', w) for w in plain[op]]}\n  variant {[getattr(w, 'text', w) for w in chosen[op]]}")
                break
    print(f"{len(ops)} opcodes rewritten, {run} states run: {bad} differ")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
