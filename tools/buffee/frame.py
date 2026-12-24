#!/usr/bin/env python3
"""Sends one of the UART service's frames to a Buffee and prints the answer (docs/buffee/BOOT_STAGES.md). The service listens in every stage, whatever the
board is doing:

    frame.py ST                    the status line: the stage running, the reset cause, every slot's state and build
    frame.py RS                    resets the board
    frame.py P1 | P2 | U1 | U2     empties PJIT slot 1 or 2, runtime slot 1 or 2, then resets
    frame.py RN                    PJIT hands back to the runtime, which waits for a bundle over XMODEM to run once (tools/buffee/run_local.py sends one)
    frame.py EX                    PJIT prints its exit report, then the board resets
    frame.py BX --yes-erase        erases the bootloader: the ROM's UART boot comes next (tools/buffee/install.py puts one back)
    frame.py XX --yes-erase        erases the boot's 6 MB of the flash

The settings, for the next boot (the runtime or PJIT answers them; docs/getting-started.md), several in turn:
    frame.py PX | PC               pace off / 100 %
    frame.py MX | MC | MF          MapROM off / a copy of the Amiga's ROM / the ROM image in the flash
    frame.py FD | FE               fast RAM off (the regions kept) / on (8 MB at $200000 where none is set)
    frame.py LP | NP               the ARM at 300 MHz, 1.10 V / 1000 MHz, 1.35 V
    frame.py TS | TF               the short self-test / the full one at every boot
    frame.py TB | TN               the test of the lines to the Amiga on / off
    frame.py VB | VQ               the boot report at every boot / quiet
    frame.py KS | KN | KA          the board's kind: with the byte swapper / without / from the Kickstart
    frame.py SE                    shows the settings on one line
    frame.py DF                    the defaults: the next boot is a first boot (sent twice)

[--port P] [--watch S] keeps printing what the board says for S seconds after the answer. BX, XX and DF are sent twice, as the board wants them.
"""
import argparse
import sys
import time

sys.path.insert(0, __file__.rsplit("/", 1)[0])
from uart import add_port_argument, default_port, frame, open_port

ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
SETTINGS = ["PX", "PC", "MX", "MC", "MF", "FD", "FE", "LP", "NP", "TS", "TF", "TB", "TN", "VB", "VQ", "KS", "KN", "KA", "SE", "DF"]
ap.add_argument("command", nargs="+", choices=["ST", "RS", "P1", "P2", "U1", "U2", "RN", "EX", "BX", "XX"] + SETTINGS)
ap.add_argument("--yes-erase", action="store_true", help="needed for BX and XX")
ap.add_argument("--watch", type=float, default=0, help="seconds to keep printing the console after the answer")
add_port_argument(ap)
a = ap.parse_args()
for c in a.command:
    if c in ("BX", "XX") and not a.yes_erase:
        sys.exit("%s erases %s: pass --yes-erase" % (c, "the bootloader" if c == "BX" else "the boot's 6 MB of the flash"))
s = open_port(a.port or default_port())
for c in a.command:
    r = frame(s, c)
    if r is not None and "AGAIN " + c in r:
        r = frame(s, c)
    if r is None:
        sys.exit("%s: no answer (is the board powered? another program holding the port? a runtime or PJIT older than 1.1.3 answers no settings)" % c)
    sys.stdout.write(r.replace("\r", ""))
    if "FAIL " + c in r or "?? " + c in r:
        sys.exit(1)
t = time.time()
while time.time() - t < a.watch:
    d = s.read(4096)
    if d:
        sys.stdout.write(d.decode("latin1").replace("\r", ""))
        sys.stdout.flush()
