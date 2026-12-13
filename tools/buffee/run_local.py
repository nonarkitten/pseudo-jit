#!/usr/bin/env python3
"""Runs a PJIT payload bundle on Buffee once, from RAM, with the UART (FTDI) plugged straight into this machine; nothing is written to the flash:
  run_local.py [--port /dev/cu.usbserial-XXXX] bundle.lzt [seconds to watch, default 60] [--report]
The board must have booted to PJIT (from the flash, or another bundle run this way). The UART service's RN frame hands it back to the runtime, which waits
for a bundle over XMODEM and runs it behind a clean Amiga reset (docs/buffee/BOOT_STAGES.md); then the payload's output is streamed, and what is typed here
goes to the board. --report ends the run with the EX frame: the payload prints its exit report, and the board resets and boots the flash's PJIT again.
"""

import argparse
import os
import select
import sys
import termios
import time
import tty

from uart import add_port_argument, default_port, open_port, run_bundle, stop_report

ap = argparse.ArgumentParser()
ap.add_argument("bundle")
ap.add_argument("seconds", nargs="?", type=float, default=60)
ap.add_argument("--report", action="store_true", help="end with EX: the payload's exit report, then a reset")
add_port_argument(ap)
a = ap.parse_args()
s = open_port(a.port or default_port(), timeout=0.05)
data = open(a.bundle, "rb").read()
echo = lambda d: (sys.stdout.write(d), sys.stdout.flush())
t0 = time.time()
if not run_bundle(s, data, echo=echo):
    sys.exit("\nthe bundle did not go over (no runtime asking for one after RN: is PJIT running? `frame.py ST` says)")
print("\nxmodem: %d bytes in %.1f s" % (len(data), time.time() - t0), flush=True)
tty_ok = sys.stdin.isatty()
if tty_ok:
    old = termios.tcgetattr(sys.stdin)
    tty.setcbreak(sys.stdin.fileno())
try:
    t1 = time.time()
    while time.time() - t1 < a.seconds:
        d = s.read(512)
        if d:
            echo(d.decode("latin1"))
        if tty_ok and select.select([sys.stdin], [], [], 0)[0]:
            s.write(os.read(sys.stdin.fileno(), 16))
finally:
    if tty_ok:
        termios.tcsetattr(sys.stdin, termios.TCSADRAIN, old)
if a.report and stop_report(s, echo=echo) is None:
    print("\n(no report: the payload did not stop on EX)")
