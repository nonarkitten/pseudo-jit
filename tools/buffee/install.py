#!/usr/bin/env python3
"""Installs the staged boot on a Buffee over the UART alone (docs/buffee/BOOT_STAGES.md): the bootloader, runtime slot 1 and PJIT slot 1, or any of them.

    install.py [--boot miniboot.bin] [--runtime runtime.slot] [--pjit buffee_boot.slot] [--yes-erase] [--port P]
    install.py --all [--yes-erase]        the three, from build/firmware/ (or from the directory this script is in, as in the firmware zip)
    install.py ... --set MC,FE,KN         then the settings' frames, in turn (frame.py lists them)

How: the slots to fill are emptied with the UART service's frames (P2, P1, U2, U1; each resets the board), and every stage that then finds nothing to start
waits for it over XMODEM, which this script answers. A new bootloader takes BX (the bootloader erased): the AM335x ROM then waits for one over its UART boot
('CCC'), the bootloader it is sent finds an empty flash and writes itself there. A board that is already at the ROM's 'CCC' (new, or after BX) needs no
frame. Emptying a slot that holds an image needs --yes-erase. Flash writes on Renee's boards need her go.

A board in a programming jig, with power and no Amiga, takes all three the same way: with no clock from a host the runtime makes a bench boot, which asks for
PJIT when the flash has none and then waits for frames, writing nothing to the EEPROM (the first boot in an Amiga stays a first boot). It waits up to 10 s for a
late clock first.
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from uart import add_port_argument, default_port, open_port, status, xmodem_send

here = os.path.dirname(os.path.abspath(__file__))
ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
ap.add_argument("--boot", help="the bootloader image (make miniboot: build/miniboot/miniboot.bin)")
ap.add_argument("--runtime", help="the runtime's slot image (make runtime-slot: build/bootloader/asn/runtime.slot)")
ap.add_argument("--pjit", help="a PJIT bundle's slot image (make firmware: build/firmware/buffee_boot.slot)")
ap.add_argument("--all", action="store_true", help="the three from build/firmware/ or from this script's directory")
ap.add_argument("--yes-erase", action="store_true", help="allow emptying slots (and the bootloader) that hold an image")
ap.add_argument("--set", help="settings' frames to send at the end, comma separated (MC,FE,KN: frame.py lists them)")
add_port_argument(ap)
a = ap.parse_args()
if a.all:
    d = here if os.path.exists(os.path.join(here, "miniboot.bin")) else "build/firmware"
    a.boot, a.runtime, a.pjit = (os.path.join(d, f) for f in ("miniboot.bin", "runtime.slot", "buffee_boot.slot"))
if not (a.boot or a.runtime or a.pjit or a.set):
    ap.error("nothing to install: --boot, --runtime, --pjit, --all or --set")
frames = [f.strip().upper() for f in a.set.split(",") if f.strip()] if a.set else []
if any(len(f) != 2 or f in ("ST", "RS", "P1", "P2", "U1", "U2", "BX", "XX", "RN", "EX") for f in frames):
    ap.error("--set takes the settings' frames only (frame.py lists them)")
files = {k: open(v, "rb").read() for k, v in (("boot", a.boot), ("runtime", a.runtime), ("pjit", a.pjit)) if v}
for k, magic in (("runtime", b"PJRT"), ("pjit", b"PJJT")):
    if k in files and files[k][:4] != magic:
        sys.exit("%s is not a %s slot image (make %s)" % (getattr(a, k), k, "runtime-slot" if k == "runtime" else "firmware"))
s = open_port(a.port or default_port())


class Console:
    """Everything the board prints, kept: each wait looks from where the last one stopped, so a prompt that came early is not lost."""

    def __init__(self, port):
        self.s, self.text, self.pos = port, "", 0

    def pump(self, secs=0.05):
        t = time.time()
        while True:
            d = self.s.read(4096).decode("latin1")
            if d:
                self.text += d
                sys.stdout.write(d.replace("\r", ""))
                sys.stdout.flush()
            if time.time() - t >= secs:
                return

    def expect(self, pattern, limit):
        """The first match of `pattern` after the last one taken, waiting up to `limit` s; None if none came."""
        rx, t = re.compile(pattern), time.time()
        while True:
            m = rx.search(self.text, self.pos)
            if m:
                self.pos = m.end()
                return m.group(0)
            if time.time() - t > limit:
                return None
            self.pump(0.1)

    def skip(self):
        """Forgets what came so far (an XMODEM sender reads the port itself from here on)."""
        self.pump(0.3)
        self.pos = len(self.text)


con = Console(s)


def erase(cmd):
    """One of P1 P2 U1 U2 BX, then the board's reset."""
    for _ in range(2 if cmd == "BX" else 1):
        s.write(b"BUF![" + cmd.encode() + b"]")
        if con.expect(r"(OK|AGAIN|\?\?) " + cmd, 5) is None:
            sys.exit("no answer to %s" % cmd)
    if con.expect(r"RESET", 15) is None:
        sys.exit("no reset after %s" % cmd)


def send(what, prompt, written, limit=90, tries=3):
    """Waits for a stage's XMODEM prompt, sends the image, waits for the line that says it was written. A stage that missed it times out and asks again, and
    the image goes again."""
    for _ in range(tries):
        if con.expect(prompt, limit) is None:
            sys.exit("\nno XMODEM prompt for the %s" % what)
        con.skip()
        t = time.time()
        if not xmodem_send(s, files[what]):
            print("\n(the XMODEM transfer of the %s failed: again at the next prompt)" % what, flush=True)
            continue
        print("\n(%s: %d bytes in %.0f s)" % (what, len(files[what]), time.time() - t), flush=True)
        r = con.expect(written, 60)
        if r is not None and "not written" not in r and "NOT written" not in r:
            return
        print("\n(the %s was not written: again at the next prompt)" % what, flush=True)
    sys.exit("\nthe %s was not written" % what)


st = status(s)
if st is None and "boot" not in files:
    sys.exit("the board does not answer: is it powered, at the ROM's 'CCC' (then pass --boot), or is another program holding the port?")
print("status: %s" % (" ".join("%s=%s" % kv for kv in st.items()) if st else "no answer (the ROM's UART boot?)"), flush=True)
full = lambda k: st and not st.get(k, "empty").startswith("empty")
need = [c for c, k, f in (("P2", "pj2", "pjit"), ("P1", "pj1", "pjit"), ("U2", "rt2", "runtime"), ("U1", "rt1", "runtime")) if f in files and full(k)]
if st and "boot" in files:
    need.append("BX")
if need and not a.yes_erase:
    sys.exit("this empties %s (they hold images): pass --yes-erase" % ", ".join(need))
for c in need:
    erase(c)

if "boot" in files:
    print("waiting for the ROM's UART boot ('CCC'; power the board on if it is off)", flush=True)
    if con.expect(r"CC", 120) is None:
        sys.exit("the ROM does not ask for an image")
    con.skip()
    if not xmodem_send(s, files["boot"]):
        sys.exit("the XMODEM transfer of the bootloader failed")
    r = con.expect(r"bootloader written|bootloader NOT written|Buffee runtime|no runtime", 30)
    if r is None or "NOT written" in r:
        sys.exit("\nthe bootloader was not written")
if "runtime" in files:
    send("runtime", r"no runtime: waiting for slot 1", r"runtime 1 written|runtime 1 not written")
if "pjit" in files:
    send("pjit", r"no PJIT: waiting for slot 1", r"PJIT 1 written|PJIT 1 not written")
if files:
    r = con.expect(r"Starting PJIT|Bench boot: [^\n]*", 90)
    if r is None:
        sys.exit("\nPJIT did not start")
    if "Bench boot: the DDR or the flash failed" in r:
        sys.exit("\nthe board failed its checks of the DDR or the flash")
con.pump(2)
for f in frames:
    for _ in range(2 if f == "DF" else 1):
        s.write(b"BUF![" + f.encode() + b"]")
        r = con.expect(r"(?:OK|AGAIN|FAIL|\?\?) " + f + r"\b[^\n]*", 5)
        if r is None:
            sys.exit("\nno answer to %s (a runtime or PJIT older than 1.1.3 answers no settings)" % f)
    if not r.startswith("OK"):
        sys.exit("\n%s: %s" % (f, r.strip()))
st = status(s)
print("\nstatus: %s" % (" ".join("%s=%s" % kv for kv in st.items()) if st else "no answer"))
