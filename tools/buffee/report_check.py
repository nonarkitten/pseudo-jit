"""Judges a payload's exit report (the lines buffee_boot prints when `BUF![EX]` stops it) for the soak tools (soak.py, uart_watch.py):
  flags, summary = judge(report_text, seconds_the_guest_ran, expect_mb=None)
flags is "" for a healthy report, else a list of what is wrong (" FATAL", " ABORTS", " TRAP(vector@pc,...)", " LOW-IRQ-RATE", " MEM(...)", " no LIVE line");
summary is one line of counts. Exceptions that are no fault: the 68010 probe `MOVEC` at $F80C3A (vector 4) and the 68020+ probes some software runs
(line-F, `PMOVE`: words F017 4E00)."""

import re


def judge(rep, seconds, expect_mb=None, boot=""):
    f = ""
    m = re.search(r"LIVE: (\d+) exceptions delivered", rep)
    if not m:
        return " no LIVE line", None
    n = int(m.group(1))
    rate = n / seconds if seconds > 0 else 0
    mem = re.search(r"\[MEM\] (\d+) MB of guest RAM", boot or rep)
    if expect_mb is not None and (mem is None or int(mem.group(1)) != expect_mb):
        f += " MEM(%s != %s)" % (mem.group(1) if mem else "none", expect_mb)
    if "[ABT]" in rep or "FATAL" in rep:
        f += " FATAL"
    if not re.search(r"ABORTS: 0 bus errors, 0 address errors", rep):
        f += " ABORTS"
    traps = re.findall(r"^\s+([0-9A-F]+)@([0-9A-F]+):((?: [0-9A-F]{4})+)", rep, re.M)
    odd = [t[:2] for t in traps if t[:2] != ("4", "F80C3A") and not (t[0] == "B" and "F017 4E00" in t[2])]
    if odd:
        f += " TRAP(%s)" % ",".join("%s@%s" % t for t in odd[:4])
    if rate < 20:
        f += " LOW-IRQ-RATE"
    sm = re.search(r"SMC: (\d+) write faults .*?\((\d+) hit translated code, (\d+) not decoded\), (\d+) flushes", rep)
    return f, "%d exc %.0f/s, SMC %s hits %s flushes %s" % (
        n, rate, sm.group(1) if sm else "?", sm.group(2) if sm else "?", sm.group(4) if sm else "?")
