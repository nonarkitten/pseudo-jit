#!/usr/bin/env python3
"""Prints the results held in AIBB 6.x module files (Make Module, or the comparison modules that ship with AIBB) side by side.

A module is 1,760 bytes: the machine's name at offset 4, its memory list, then the results from offset 0x410 as 10-byte records, a big-endian IEEE double
and two flag bytes (01 01 when the test ran). The records come in groups of eight. The first group is the integer tests in AIBB's order, the third the
floating-point tests through the IEEE libraries. The second and fourth groups are the same tests built for a 68020 and later, and groups five to eight
use an FPU; a 68000 leaves those empty. Five records follow the eighth group (the graphics tests among them); what each holds is not known here, so
they are printed as they are.

Most results are times (lower is faster); Dhrystone is Dhrystones per second and Flops a rate (higher is faster). With --ratio the first module is the
reference and every other column is its speed relative to that one, for the named tests.

  python3 tools/amiga/aibb_module.py [--ratio] MODULE [MODULE ...]
"""
import argparse
import struct

INTEGER = ["EmuTest", "Sieve", "Dhrystone", "Sort", "Matrix", "IMath", "MemTest", "InstTest"]
FLOAT = ["Savage", "FMath", "FMatrix", "BeachBall", "Flops", "TranTest", "FTrace", "CplxTest"]
RATES = {"Dhrystone", "Flops"}
GROUPS = [("integer, 68000", INTEGER), ("integer, 68020+", INTEGER), ("float, IEEE libraries", FLOAT), ("float, IEEE libraries, 68020+", FLOAT),
          ("FPU group 5", None), ("FPU group 6", None), ("FPU group 7", None), ("FPU group 8", None), ("the five records after the groups", None)]
BASE = 0x410


def load(path):
    d = open(path, "rb").read()
    name = d[4:24].split(b"\0")[0].decode("latin-1")
    recs = []
    for i in range(BASE, len(d) - 9, 10):
        v, fl = struct.unpack(">dH", d[i:i + 10])
        recs.append(v if fl & 1 else None)
    return name, recs


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--ratio", action="store_true", help="speed of each module relative to the first (above 1 is faster)")
    ap.add_argument("modules", nargs="+")
    a = ap.parse_args()
    mods = [load(p) for p in a.modules]
    print("%-12s" % "" + "".join("%14s" % n[:13] for n, _ in mods))
    for g, (title, names) in enumerate(GROUPS):
        rows = range(g * 8, g * 8 + (5 if names is None and g == 8 else 8))
        shown = mods[:1] if a.ratio and names else mods
        if all(m[1][r] is None for m in shown for r in rows if r < len(m[1])):
            continue
        print("-- " + title)
        for k, r in enumerate(rows):
            label = names[k] if names else "#%d" % (k + 1)
            cells = []
            ref = mods[0][1][r]
            for _, recs in mods:
                v = recs[r] if r < len(recs) else None
                if v is None or (a.ratio and names and not ref):
                    cells.append("%14s" % "-")
                elif a.ratio and names:
                    s = v / ref if label in RATES else (ref / v if v else 0.0)
                    cells.append("%14.2f" % s)
                else:
                    cells.append("%14.6g" % v)
            print("%-12s" % label + "".join(cells))


if __name__ == "__main__":
    main()
