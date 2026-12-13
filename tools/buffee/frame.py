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

[--port P] [--watch S] keeps printing what the board says for S seconds after the answer. BX and XX are sent twice, as the service wants them.
"""
import argparse
import sys
import time

sys.path.insert(0, __file__.rsplit("/", 1)[0])
from uart import add_port_argument, default_port, frame, open_port

ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
ap.add_argument("command", choices=["ST", "RS", "P1", "P2", "U1", "U2", "RN", "EX", "BX", "XX"])
ap.add_argument("--yes-erase", action="store_true", help="needed for BX and XX")
ap.add_argument("--watch", type=float, default=0, help="seconds to keep printing the console after the answer")
add_port_argument(ap)
a = ap.parse_args()
if a.command in ("BX", "XX") and not a.yes_erase:
    sys.exit("%s erases %s: pass --yes-erase" % (a.command, "the bootloader" if a.command == "BX" else "the boot's 6 MB of the flash"))
s = open_port(a.port or default_port())
r = frame(s, a.command)
if r is not None and "AGAIN " + a.command in r:
    r = frame(s, a.command)
if r is None:
    sys.exit("no answer (is the board powered? another program holding the port?)")
sys.stdout.write(r.replace("\r", ""))
t = time.time()
while time.time() - t < a.watch:
    d = s.read(4096)
    if d:
        sys.stdout.write(d.decode("latin1").replace("\r", ""))
        sys.stdout.flush()
