"""setends.py IMAGE.elf [N | LO-HI]: the SETEND instructions in a linked image; exits 1 unless there are N (default 1), or LO to HI.

A big-endian (BE8) image runs E=BE throughout: its start-up holds the only SETEND, and one anywhere else (the runtime, a generated
table, a test) is a little-endian build's bracket that the big-endian build should have dropped. Every word of every section the
image loads is looked at, code and data alike (the tables are code in data sections), as a BE8 image stores code: little-endian.

Usage from the Makefile (mk/qemu.mk) after each big-endian link; by hand it prints where each one is.
"""
import struct
import subprocess
import sys
import tempfile
import os


def loaded_sections(elf):
    """(name, address) of every section with contents."""
    lines = subprocess.run(["arm-none-eabi-objdump", "-h", elf], capture_output=True, text=True, check=True).stdout.split("\n")
    for i, line in enumerate(lines[:-1]):
        f = line.split()
        if len(f) >= 7 and f[0].isdigit() and "CONTENTS" in lines[i + 1]:
            yield f[1], int(f[3], 16)


def setends(elf):
    """(address, word) of each SETEND (0xF1010000, E in bit 9) on a word boundary."""
    found = []
    for name, vma in loaded_sections(elf):
        fd, tmp = tempfile.mkstemp()
        os.close(fd)
        try:
            subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", "-j", name, elf, tmp], check=True)
            data = open(tmp, "rb").read()
        finally:
            os.unlink(tmp)
        for k in range(0, len(data) - 3, 4):
            w = struct.unpack_from("<I", data, k)[0]
            if w & 0xFFFFFDFF == 0xF1010000:
                found.append((name, vma + k, w))
    return found


def main():
    elf = sys.argv[1]
    want = sys.argv[2] if len(sys.argv) > 2 else "1"
    lo, hi = (int(x) for x in want.split("-")) if "-" in want else (int(want), int(want))
    found = setends(elf)
    if not lo <= len(found) <= hi:
        print("%s: %d SETENDs, %s expected" % (elf, len(found), want))
        for name, at, w in found:
            print("  %s 0x%08X: setend %s" % (name, at, "be" if w & 0x200 else "le"))
        sys.exit(1)


if __name__ == "__main__":
    main()
