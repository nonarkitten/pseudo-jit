"""Serial-port helpers shared by the board tools in this directory.

The board talks 115200 8N1 on the UART header (an FTDI USB-serial adapter). The bootloader's UART service listens in every stage for frames
(docs/buffee/BOOT_STAGES.md): `BUF![` two characters `]`, answered with a line `OK xx`, `AGAIN xx` or `?? xx`. The AM335x boot ROM, the bootloader and
the runtime take files over XMODEM-CRC when they wait for one. The tools find the adapter by themselves: `--port` (or the BUFFEE_PORT environment
variable) wins, otherwise the only USB-serial adapter present is used.
"""

import glob
import os
import re
import sys
import time

import serial
from xmodem import XMODEM

BAUD = 115200
PORT_HELP = "serial port (default: $BUFFEE_PORT, else the only USB-serial adapter found)"


def default_port():
    """$BUFFEE_PORT, else the only /dev/cu.usbserial-* (macOS) or /dev/ttyUSB* (Linux) present."""
    port = os.environ.get("BUFFEE_PORT")
    if port:
        return port
    found = sorted(glob.glob("/dev/cu.usbserial-*") + glob.glob("/dev/ttyUSB*"))
    if len(found) == 1:
        return found[0]
    if not found:
        sys.exit("no USB-serial adapter found: plug the FTDI cable in, or pass --port / set BUFFEE_PORT")
    sys.exit("several serial ports found (%s): pass --port or set BUFFEE_PORT" % ", ".join(found))


def add_port_argument(parser):
    """Adds --port to an argparse parser; resolve it with `args.port = args.port or default_port()`."""
    parser.add_argument("--port", default=None, help=PORT_HELP)


def open_port(port=None, timeout=0.05):
    """Opens the board's UART; says what to do if another program (a terminal emulator) holds it."""
    port = port or default_port()
    try:
        return serial.Serial(port, BAUD, timeout=timeout)
    except serial.SerialException as e:
        sys.exit(
            "cannot open %s: %s\n(another program has the port? close the terminal emulator and run this again)"
            % (port, e)
        )


class _Stream:
    """The bytes to send, with the read() method python-xmodem wants."""

    def __init__(self, data):
        self.data, self.pos = data, 0

    def read(self, n):
        chunk = self.data[self.pos : self.pos + n]
        self.pos += n
        return chunk


def xmodem_send(s, data, retry=16, timeout=30):
    """Sends `data` (bytes) over the open serial port `s` as XMODEM with 128-byte blocks (CRC when the
    receiver asks for it, which the boot ROM and the bootloader do).  True when everything was acknowledged.
    Data holding the bootloader's frame key is refused: the UART service would act on a frame inside it.
    """
    if b"BUF![" in data:
        print("the data holds the frame key BUF![ (at offset %d): not sent" % data.index(b"BUF!["), flush=True)
        return False

    def getc(n, timeout=1):
        s.timeout = timeout
        return s.read(n) or None

    def putc(d, timeout=1):
        s.write_timeout = timeout
        return s.write(d)

    return XMODEM(getc, putc, mode="xmodem").send(_Stream(data), retry=retry, timeout=timeout, quiet=True)


FRAME_KEY = b"BUF!"


def frame(s, cmd, wait=3.0):
    """Sends the frame for `cmd` (two characters) and returns everything read until its answer line (OK / AGAIN / FAIL / ??, and what
    follows on that line), or None if none came within `wait` seconds. `ST` returns the status line."""
    s.write(FRAME_KEY + b"[" + cmd.encode() + b"]")
    buf, t = "", time.time()
    want = re.compile(r"(?:OK|AGAIN|FAIL|\?\?) %s\b[^\n]*\n|ST stage=[^\n]*\n" % re.escape(cmd))
    while time.time() - t < wait:
        buf += s.read(4096).decode("latin1")
        if want.search(buf):
            return buf
    return None


def status(s, wait=3.0):
    """The ST line as a dict: stage, rst, rt, pj and rt1, rt2, pj1, pj2 (the slot's state, its build in brackets), or None."""
    r = frame(s, "ST", wait)
    m = r and re.search(r"ST (stage=[^\n]*)", r)
    if not m:
        return None
    return dict(re.findall(r"(\w+)=([^\s(]+(?:\([^)]*\))?)", m.group(1)))


def wait_for(s, pattern, limit, echo=None):
    """Reads until `pattern` (a regular expression) shows; returns what was read (None at the time limit). echo: a callable for each chunk."""
    buf, t = "", time.time()
    rx = re.compile(pattern)
    while time.time() - t < limit:
        d = s.read(4096).decode("latin1")
        if d:
            buf += d
            if echo:
                echo(d)
            if rx.search(buf):
                return buf
    return None


def collect(s, seconds, echo=None):
    """Everything the board prints for `seconds`."""
    buf, t = "", time.time()
    while time.time() - t < seconds:
        d = s.read(4096).decode("latin1")
        if d:
            buf += d
            if echo:
                echo(d)
    return buf


def run_bundle(s, data, tries=3, echo=None):
    """Runs a PJIT bundle (.lzt, or a slot image) once from RAM, nothing stored: RN, then XMODEM when the runtime asks for it. A PJIT that does not stop
    (a hung bus, which the watchdog then resets) gets RN again once the board has booted. True when the bundle went over."""
    for _ in range(tries):
        r = frame(s, "RN")
        if r and "?? RN" in r:                          # the bootloader alone (no runtime): it cannot run a bundle
            return False
        if wait_for(s, r"RN: waiting for a bundle", 25, echo) is not None:
            time.sleep(0.5)
            s.read(4096)                                # (the first 'C' of the receiver)
            return xmodem_send(s, data)
        wait_for(s, r"Starting PJIT", 20, echo)
    return False


def stop_report(s, limit=30, echo=None):
    """EX: the running PJIT prints its exit report and the board resets. Returns what came up to the new boot's first line (None if PJIT did not stop)."""
    if frame(s, "EX") is None:
        return None
    return wait_for(s, r"Buffee boot ", limit, echo)


def boot_flash(s, limit=40, echo=None):
    """RS: the board resets and boots PJIT from the flash. Returns what came up to the guest's start (None if it did not start)."""
    frame(s, "RS")
    return wait_for(s, r"starting at \$[0-9A-F]+", limit, echo)
