#!/usr/bin/env python3
"""Watches a running PJIT through the J-Link alone (no UART) for a long soak:
  jtag_watch.py out_prefix [--elf build/fw/bbb/buffee_boot.elf] [--every 5] [--hours 16] [--cycle 0] [--interface interface/jlink.cfg] [--speed 150]
Every --every minutes the ARM is halted for as long as it takes to read PJIT's own counters (through the core, so through its caches), then resumed (the
staged boot's watchdog, which counts on through a halt, is stopped first: this soak goes without it); <out>.log
gets a line each time, <out>.events what changed:
* the exceptions delivered must grow (else the guest is stuck: a flag); a count lower than before is a new boot: one with the target lost in between is a power cycle
  or a reset of this script's, one without is a reset of the Amiga's (Ctrl-A-A, or exec's reboot after a Guru): a flag;
* a bus or address error delivered to the guest is a flag;
* the exceptions that are not interrupts (pjit_xlog: vector @ guest PC after the instruction) are listed as they come; anything but the 68010 probe (4@F80C3A)
  and the line-F probes from RAM (vector B below $F80000: SetPatch, SysInfo) is a flag, and for one in chip RAM the words around its PC go into <out>.dumps,
  read from the bus before the ARM resumes. A change of the dead-end alert exec keeps at $100 (a Guru, then a reboot) is a flag.
--cycle n resets the board through the J-Link's nSRST (tools/buffee/reset.sh) every n minutes; the runtime pulls the Amiga's RESET as it starts, so the Amiga
warm-starts as after Ctrl-A-A (chip RAM and $100 kept). The board found in the bootloader or the runtime (a boot that did not reach PJIT) is a flag. When the target goes away (the Amiga switched off), OpenOCD is restarted every 10 s until the board answers, and the next read must show a fresh boot that runs.
OpenOCD is started without a reset configuration, so connecting never resets the board. The ELF must be the image the board runs: its symbols give the
counters' addresses. Nothing is written to the board's memory."""

import argparse, os, shutil, socket, subprocess, sys, tempfile, time

ap = argparse.ArgumentParser()
ap.add_argument("out")
ap.add_argument("--elf", default="build/fw/bbb/buffee_boot.elf")
ap.add_argument("--every", type=float, default=5, help="minutes between reads")
ap.add_argument("--hours", type=float, default=16)
ap.add_argument("--cycle", type=float, default=0, help="minutes between resets of the board through nSRST (0: none)")
ap.add_argument("--interface", default="interface/jlink.cfg")
ap.add_argument("--speed", type=int, default=150)
ap.add_argument("--openocd")
a = ap.parse_args()

SYMS = ("pjit_dlog_count", "pjit_xlog", "pjit_xlog_pos", "buffee_abort_bus", "buffee_abort_addr", "buffee_smc_faults", "buffee_smc_hits", "buffee_smc_flushes")
nm = subprocess.run(["arm-none-eabi-nm", a.elf], capture_output=True, text=True).stdout.split("\n")
addr = {p[2]: int(p[0], 16) for p in (l.split() for l in nm) if len(p) == 3 and p[2] in SYMS}
missing = [x for x in SYMS if x not in addr]
if missing:
    sys.exit("%s has no %s" % (a.elf, ", ".join(missing)))
log = open(a.out + ".log", "a")
ev = open(a.out + ".events", "a")


def stamp():
    return time.strftime("%Y-%m-%d %H:%M:%S")


def event(t):
    line = "%s %s" % (stamp(), t)
    print(line, flush=True)
    ev.write(line + "\n")
    ev.flush()


class OCD:
    def __init__(self):
        exe = a.openocd or shutil.which("openocd")
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        self.port = s.getsockname()[1]
        s.close()
        argv = [exe, "-c", "gdb_port disabled", "-c", "telnet_port disabled", "-c", "tcl_port %d" % self.port, "-f", a.interface,
                "-c", "transport select jtag", "-c", "adapter speed %d" % a.speed, "-f", "target/am335x.cfg", "-c", "init", "-c", "targets am335x.cpu"]
        self.out = tempfile.TemporaryFile()
        self.p = subprocess.Popen(argv, stdout=self.out, stderr=subprocess.STDOUT)
        self.sock = None
        end = time.time() + 15
        while time.time() < end and self.p.poll() is None:
            try:
                self.sock = socket.create_connection(("127.0.0.1", self.port), timeout=1)
                break
            except OSError:
                time.sleep(0.2)
        if not self.sock:
            self.close()
            raise IOError("OpenOCD did not start")
        self.sock.settimeout(30)

    def cmd(self, c):
        self.sock.sendall(c.encode() + b"\x1a")
        buf = b""
        while not buf.endswith(b"\x1a"):
            d = self.sock.recv(65536)
            if not d:
                raise IOError("OpenOCD went away")
            buf += d
        return buf[:-1].decode(errors="replace")

    def words(self, at, n):
        r = self.cmd("read_memory 0x%x 32 %d" % (at, n))
        try:
            return [int(x, 0) for x in r.split()]
        except ValueError:
            raise IOError("reading %08X: %s" % (at, r.strip()))

    def close(self):
        try:
            if self.sock:
                self.sock.sendall(b"shutdown\x1a")
                self.sock.close()
        except OSError:
            pass
        try:
            self.p.wait(5)
        except Exception:
            self.p.kill()


def sample(o):
    """Halt, read the counters, resume: -> (dict, milliseconds halted)."""
    t = time.time()
    o.cmd("halt 2000")
    o.cmd("catch disable_watchdog")                     # (after every boot the bootloader starts it again)
    if o.cmd("am335x.cpu curstate").strip() != "halted":
        raise IOError("the ARM does not halt")
    try:
        try:
            v = read_counters(o)
            dump_new_traps(o, v)
            h = [int(x, 0) for x in o.cmd("read_memory 0x%x 16 4" % (BUS_ALIAS | 0x100)).split()]
            v["alert"] = (h[0] << 16 | h[1], h[2] << 16 | h[3])     # exec's dead-end alert (the number, then the task or address), kept at $100 through the reboot that follows
        except IOError:
            pc = int(o.cmd("reg pc").split(":")[-1].split()[0], 0)
            if 0x402F0000 <= pc < 0x40310000:
                raise InBootloader(pc)                    # the bootloader and the runtime run from the on-chip RAM: PJIT's addresses are not mapped
            raise
    finally:
        o.cmd("resume")
    return v, (time.time() - t) * 1000


class InBootloader(Exception):
    pass


n_samples = 0


def read_counters(o):
    """The counters in as few reads as their addresses allow (each read is a round trip over the JTAG clock, with the ARM halted): the words from
    pjit_dlog_count to the end of pjit_xlog in one when they are close, the two abort counters in one when adjacent, the write-detection counters every
    sixth time only."""
    global n_samples
    v = {}
    lo, hi = addr["pjit_dlog_count"], addr["pjit_xlog"] + 128
    if lo < addr["pjit_xlog_pos"] < hi and hi - lo <= 1024:
        w = o.words(lo, (hi - lo) // 4)
        v["pjit_dlog_count"], v["pjit_xlog_pos"] = w[0], w[(addr["pjit_xlog_pos"] - lo) // 4]
        v["pjit_xlog"] = w[(addr["pjit_xlog"] - lo) // 4:][:32]
    else:
        v["pjit_dlog_count"], v["pjit_xlog_pos"] = o.words(lo, 1)[0], o.words(addr["pjit_xlog_pos"], 1)[0]
        v["pjit_xlog"] = o.words(addr["pjit_xlog"], 32)
    if abs(addr["buffee_abort_bus"] - addr["buffee_abort_addr"]) == 4:
        w = o.words(min(addr["buffee_abort_bus"], addr["buffee_abort_addr"]), 2)
        v["buffee_abort_bus"], v["buffee_abort_addr"] = (w[1], w[0]) if addr["buffee_abort_addr"] < addr["buffee_abort_bus"] else (w[0], w[1])
    else:
        v["buffee_abort_bus"], v["buffee_abort_addr"] = o.words(addr["buffee_abort_bus"], 1)[0], o.words(addr["buffee_abort_addr"], 1)[0]
    if n_samples % 6 == 0 or "smc" not in read_counters.__dict__:
        read_counters.smc = [o.words(addr[k], 1)[0] for k in ("buffee_smc_faults", "buffee_smc_hits", "buffee_smc_flushes")]
    v["buffee_smc_faults"], v["buffee_smc_hits"], v["buffee_smc_flushes"] = read_counters.smc
    n_samples += 1
    return v


def known(vec, pc):
    return (vec, pc) == (4, 0xF80C3A) or (vec == 0xB and pc < 0xF80000)


BUS_ALIAS = 0x1B000000      # BUFFEE_BUS_ALIAS: the Amiga's bus, a 16-bit read there is the guest's word whether or not the board has the byte swapper
dumped = {"pos": 0, "count": 0}


def dump_new_traps(o, v):
    """While the ARM is still halted: for each exception logged since the last read that is not a known probe and has its PC in chip RAM, the words from 256
    bytes before the PC to 32 after it, read from the bus (one wrong word, or code that went astray), into <out>.dumps."""
    pos, n = v["pjit_xlog_pos"], v["pjit_dlog_count"]
    if pos < dumped["pos"] or n < dumped["count"]:
        dumped["pos"] = 0                                       # a new boot: its log starts again
    for k in range(min((pos - dumped["pos"]) // 8, 16), 0, -1):
        e = ((pos // 8 - k) & 15) * 2
        vec, pc = v["pjit_xlog"][e], v["pjit_xlog"][e + 1]
        if known(vec, pc) or not 0x100 <= pc < 0x200000:
            continue
        at = (pc - 256) & ~1
        w = [int(x, 0) for x in o.cmd("read_memory 0x%x 16 %d" % (BUS_ALIAS | at, (pc + 32 - at) // 2)).split()]
        with open(a.out + ".dumps", "a") as f:
            f.write("%s exception %X@%06X, the words %06X..%06X:\n" % (stamp(), vec, pc, at, pc + 32))
            for i in range(0, len(w), 16):
                f.write("  %06X: %s\n" % (at + 2 * i, " ".join("%04X" % x for x in w[i:i + 16])))
        event("  the code around %06X is in %s.dumps" % (pc, a.out))
    dumped["pos"], dumped["count"] = pos, n


t_end = time.time() + a.hours * 3600
o, last, n_flags, boots, alert_seen, resets = None, None, 0, 0, None, 0
next_reset = time.time() + a.cycle * 60
event("watching through the J-Link for %.1f h, a read every %.1f min (%s)" % (a.hours, a.every, a.elf))
try:
    while time.time() < t_end:
        if a.cycle and time.time() >= next_reset:
            if o:
                o.close()
            o = None
            subprocess.run(["sh", os.path.join(os.path.dirname(os.path.abspath(__file__)), "reset.sh")], capture_output=True, timeout=60)
            resets += 1
            event("reset %d through nSRST" % resets)
            next_reset = time.time() + a.cycle * 60
            last = last or {}
            last["lost"] = True
            time.sleep(5)
        if o is None:
            try:
                o = OCD()
                o.cmd("am335x.cpu curstate")
                if last is not None:
                    event("the board answers: waiting 60 s for its boot")
                    time.sleep(60)
            except IOError:
                o = None
                time.sleep(10)
                continue
        try:
            v, ms = sample(o)
        except InBootloader as e:
            n_flags += 1
            event("FLAG the board is in the bootloader or the runtime (PC %08X), not running PJIT" % e.args[0])
            last = last or {}
            last["lost"] = True
            time.sleep(a.every * 60)
            continue
        except (IOError, OSError) as e:
            event("target lost (%s): the Amiga switched off?" % str(e)[:80])
            if o:
                o.close()
            o = None
            alert_seen = None                                   # a power-off leaves whatever the RAM powers up with at $100
            last = last or {}
            last["lost"] = True
            continue
        n, pos = v["pjit_dlog_count"], v["pjit_xlog_pos"]
        log.write("%s exc %u xlog %u aborts %u/%u smc %u hits %u flushes %u (halted %.0f ms)\n" % (stamp(), n, pos // 8, v["buffee_abort_bus"], v["buffee_abort_addr"],
                  v["buffee_smc_faults"], v["buffee_smc_hits"], v["buffee_smc_flushes"], ms))
        log.flush()
        if v["alert"] != alert_seen:
            if alert_seen is not None:
                n_flags += 1
                event("FLAG a new alert at $100: %08X %08X (a Guru: the guest rebooted after it)" % v["alert"])
            else:
                event("the alert at $100 is %08X %08X" % v["alert"])
            alert_seen = v["alert"]
        if last and "pjit_dlog_count" in last:
            if n < last["pjit_dlog_count"] or last.get("lost"):
                boots += 1
                if last.get("lost"):
                    event("new boot %d (exceptions %u, was %u)" % (boots, n, last["pjit_dlog_count"]))
                else:
                    n_flags += 1
                    event("FLAG new boot %d without a power cycle or a reset of ours (exceptions %u, was %u): the Amiga reset itself" % (boots, n, last["pjit_dlog_count"]))
                read_counters.__dict__.pop("smc", None)          # (the write-detection counters are read again at once)
                last = None
            elif n == last["pjit_dlog_count"]:
                n_flags += 1
                event("FLAG no exception delivered since the last read (the guest is stuck)")
        if last and "pjit_dlog_count" in last:
            if v["buffee_abort_bus"] + v["buffee_abort_addr"] > last["buffee_abort_bus"] + last["buffee_abort_addr"]:
                n_flags += 1
                event("FLAG bus / address errors delivered: %u / %u" % (v["buffee_abort_bus"], v["buffee_abort_addr"]))
            new = min((pos - last["pjit_xlog_pos"]) // 8, 16)
            for k in range(new, 0, -1):
                e = ((pos // 8 - k) & 15) * 2
                vec, pc = v["pjit_xlog"][e], v["pjit_xlog"][e + 1]
                if not known(vec, pc):
                    n_flags += 1
                event("%sexception %X@%06X" % ("" if known(vec, pc) else "FLAG ", vec, pc))
        last = v
        time.sleep(a.every * 60)
except KeyboardInterrupt:
    pass
if o:
    o.close()
event("done: %d boots seen, %d flags" % (boots, n_flags))
