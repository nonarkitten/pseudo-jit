#!/usr/bin/env python3
"""Boots PJIT from the flash, lets the guest run, stops it and prints the exit report's summary lines:
  boot_watch.py [seconds, default 100] [--log file] [--port /dev/cu.usbserial-XXXX]
The UART service's frames do the work (docs/buffee/BOOT_STAGES.md): RS resets the board, which boots the flash's PJIT; EX makes PJIT print its exit report,
then the board resets again. For unattended checks of a boot: the TRAPS lines show every exception that is not an interrupt (an illegal instruction at PC 6
is a jump to address 0)."""
import sys, time, argparse
from uart import add_port_argument, default_port, open_port, boot_flash, collect, stop_report

ap = argparse.ArgumentParser()
ap.add_argument("seconds", nargs="?", type=float, default=100)
ap.add_argument("--log")
add_port_argument(ap)
a = ap.parse_args()
s = open_port(a.port or default_port(), timeout=0.2)
out = boot_flash(s)
if out is None:
    sys.exit("PJIT did not start after RS")
out += collect(s, a.seconds)
rep = stop_report(s)
if rep is None:
    sys.exit("PJIT did not stop on EX (a hung bus? the watchdog resets the board)")
out += rep
text = out.replace("\r", "")
if a.log:
    open(a.log, "w").write(text)
keep = ("starting at", "LIVE:", "TRAPS", "  ", "MEMLIST", "LASTEXC", "ABORTS", "STATE:", "TIER:")
show = False
for l in text.splitlines():
    if l.startswith("TRAPS"):
        show = True
    elif show and not l.startswith("  "):
        show = False
    if l.startswith(keep[:1] + keep[1:2] + keep[4:]) or l.startswith("TRAPS") or (show and l.startswith("  ")):
        print(l[:300])
