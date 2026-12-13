#!/usr/bin/env python3
"""Runs the benchmarks of tests/bbb on a Buffee board, one after the other, and keeps the console of each:
  run_bench.py BUNDLE_DIR [--out DIR] [--seconds 420] [test ...]
BUNDLE_DIR holds the bundles of `make ONBUFFEE=1 VARIANT=onbuffee onbuffee-all` (build/onbuffee/buffee). Without test names all of them run
(the default list below). Each console goes to DIR/<test>.txt (default local/bench); the last line printed per test says whether the report ended in PASS.
The board must have booted to PJIT. Each benchmark runs once from RAM (the RN frame, tools/buffee/uart.py run_bundle); when it exits the runtime resets the
board, which boots the flash's PJIT again for the next. The benchmarks' guest memory is DDR of their own: the EEPROM's guest RAM regions do not matter.
"""

import argparse, os, sys, time

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, here)
from uart import add_port_argument, default_port, open_port, run_bundle, wait_for

ALL = (
    "dhrystone tinybasic bogomips micro branch opcost cadence wcet claimcost bcache mispred tbsample tbcycles "
    "blocks blocks_cf blocks_sched dhcycles irq chain lzt callmix sram"
).split()

ap = argparse.ArgumentParser()
ap.add_argument("bundles")
ap.add_argument("tests", nargs="*")
ap.add_argument("--out", default="local/bench")
ap.add_argument("--seconds", type=int, default=420)
add_port_argument(ap)
a = ap.parse_args()
s = open_port(a.port or default_port(), timeout=0.1)
os.makedirs(a.out, exist_ok=True)

for t in a.tests or ALL:
    bundle = os.path.join(a.bundles, "bbb_%s.lzt" % t)
    if not os.path.exists(bundle):
        print("%-12s no bundle %s" % (t, bundle))
        continue
    t0 = time.time()
    log = []
    if not run_bundle(s, open(bundle, "rb").read(), echo=log.append):
        sys.exit("%s: the bundle did not go over (is PJIT running? `frame.py ST` says)" % t)
    out = wait_for(s, r"BUFFEE\] exit[^\n]*\n", a.seconds, log.append)
    wait_for(s, r"starting at|Starting PJIT", 60, log.append)          # the reset after the exit, and the flash's PJIT, ready for the next
    out = "".join(log).replace("\r", "")
    open(os.path.join(a.out, t + ".txt"), "w").write(out)
    lines = out.splitlines()
    verdict = "PASS" if "PASS" in lines else ("FAULT" if "[FAULT]" in out else "no PASS line")
    print("%-12s %-12s %4.0f s" % (t, verdict, time.time() - t0), flush=True)
