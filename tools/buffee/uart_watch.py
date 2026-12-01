#!/usr/bin/env python3
"""Watches a Buffee board's console for a long soak (the UART only, no J-Link): every line goes into <out>.log with the time, and <out>.events says what
happened, one line each (times to the millisecond):
  uart_watch.py out_prefix [--every 45] [--hours 16] [--running] [--port P]
--running: PJIT is already running when the script starts (otherwise it waits for a boot).
* A boot (the bootloader's banner) that this script did not cause is a reset or a power cycle; it must reach PJIT ("starting at") within 90 s. Nothing is sent
  while a board boots (an ESC there would stop it at the menu).
* Every --every minutes of a running PJIT: ESC x3, the report is judged (report_check.py; a flagged report goes whole into <out>.flags.txt), then menu 1
  boots PJIT from the flash again, which must start within 90 s.
* A line with [ABT] or FATAL is a flag whenever it appears. At the end (--hours, or Ctrl-C) one more report is taken. Nothing is written to the flash or
  the EEPROM."""

import argparse, sys, time
from uart import add_port_argument, default_port, open_port
import report_check

ap = argparse.ArgumentParser()
ap.add_argument("out")
ap.add_argument("--every", type=float, default=45, help="minutes between reports")
ap.add_argument("--hours", type=float, default=16)
ap.add_argument("--running", action="store_true")
add_port_argument(ap)
a = ap.parse_args()
s = open_port(a.port or default_port(), timeout=0.2)
log = open(a.out + ".log", "a")
ev = open(a.out + ".events", "a")
flags = open(a.out + ".flags.txt", "a")
t_end = time.time() + a.hours * 3600
partial = ""
state = {"running": time.time() if a.running else None, "boot": None, "last": time.time(), "boots": 0, "reports": 0, "flagged": 0, "ours": False}


def stamp():
    t = time.time()
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(t)) + ".%03d" % (t * 1000 % 1000)


def event(t):
    line = "%s %s" % (stamp(), t)
    print(line, flush=True)
    ev.write(line + "\n")
    ev.flush()


def flag(what, text=""):
    state["flagged"] += 1
    event("FLAG " + what)
    flags.write("==== %s %s ====\n%s\n" % (stamp(), what, text))
    flags.flush()


def feed(text):
    """Logs console text line by line and reacts to the markers in it; returns the text."""
    global partial
    partial += text
    while "\n" in partial:
        line, partial = partial.split("\n", 1)
        line = line.replace("\r", "")
        log.write("%s %s\n" % (stamp(), line))
        if "press ESC for the menu" in line:
            if state["running"] is not None:
                event("reset or power cycle after %.1f min of PJIT (no report: what it was doing is not known)" % ((time.time() - state["running"]) / 60))
            state["running"] = None
            state["boot"] = time.time()
            if not state["ours"]:
                state["boots"] += 1
                event("boot %d (a reset or a power cycle)" % state["boots"])
        elif "starting at" in line and state["boot"] is not None:
            event("PJIT started %.1f s after the boot banner" % (time.time() - state["boot"]))
            state["running"] = time.time()
            state["boot"] = None
            state["ours"] = False
            state["last"] = time.time()
        elif "[ABT]" in line or "FATAL" in line:
            flag("console: " + line.strip())
    log.flush()
    return text


def read(sec):
    out = ""
    t = time.time()
    while time.time() - t < sec:
        d = s.read(1)                                       # (back as soon as a byte comes, so a line's time is when it arrived, to the USB adapter's latency)
        if d:
            d += s.read(s.in_waiting)
            out += feed(d.decode("latin1"))
    return out


def report():
    """ESC x3, judge the report, boot PJIT from the flash again."""
    ran = time.time() - state["running"]
    rep = ""
    t = time.time()
    while time.time() - t < 20 and "Ready" not in rep:
        s.write(b"\x1b\x1b\x1b")
        rep += read(0.3)
    if "Ready" not in rep:
        flag("NO MENU after ESC x3 (PJIT does not answer)", rep)
        state["running"] = None
        return
    rep += read(2.0)
    state["reports"] += 1
    f, info = report_check.judge(rep, ran)
    event("report %d after %.1f min: %s%s" % (state["reports"], ran / 60, info or "", (" FLAG:" + f) if f else ""))
    if f:
        flag("report %d:%s" % (state["reports"], f), rep)
    s.write(b"\r")
    read(0.8)
    s.write(b"1\r")                                         # menu 1: boot PJIT from the flash
    state["running"] = None
    state["ours"] = True
    state["boot"] = time.time()
    t = time.time()
    while time.time() - t < 90 and state["running"] is None:
        read(0.5)
    if state["running"] is None:
        flag("PJIT did not start again after the report")


event("watching %s for %.1f h, a report every %.0f min" % (a.port or default_port(), a.hours, a.every))
try:
    while time.time() < t_end:
        read(1.0)
        if state["boot"] is not None and time.time() - state["boot"] > 90:
            flag("a boot did not reach PJIT within 90 s")
            state["boot"] = None
        if state["running"] is not None and time.time() - state["running"] > 60 and time.time() - state["last"] > a.every * 60:
            report()
            state["last"] = time.time()
except KeyboardInterrupt:
    pass
if state["running"] is not None:
    report()
event("done: %d boots, %d reports, %d flags" % (state["boots"], state["reports"], state["flagged"]))
