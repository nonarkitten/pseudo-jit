#!/usr/bin/env python3
"""Wraps an image in a slot header of the staged boot (docs/buffee/BOOT_STAGES.md): the 256-byte header page (magic, length, CRC-32, sequence, the state bytes
erased, the interface version, the build text), then the data. The result is what XMODEM sends into a slot and what the flash holds.

    mkslot.py --kind runtime|pjit|rom [--iface N] [--build TEXT] IN.bin OUT.slot
"""
import argparse, struct, sys, zlib

MAGIC = {"runtime": b"PJRT", "pjit": b"PJJT", "rom": b"PROM"}
HDR = 0x100


def slot(kind, data, iface=0, build="", seq=0):
    h = bytearray(b"\xff" * HDR)
    h[0:16] = MAGIC[kind] + struct.pack("<III", len(data), zlib.crc32(data) & 0xFFFFFFFF, seq)
    h[0x20:0x24] = struct.pack("<I", iface)
    b = build.encode()[:63] + b"\0"
    h[0x40 : 0x40 + len(b)] = b
    return bytes(h) + data


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--kind", choices=sorted(MAGIC), required=True)
    ap.add_argument("--iface", type=int, default=0, help="the interface version: a runtime's own, the one a PJIT bundle needs")
    ap.add_argument("--build", default="", help="version, date and commit")
    ap.add_argument("input")
    ap.add_argument("output")
    a = ap.parse_args()
    data = open(a.input, "rb").read()
    if b"BUF![" in data:                    # the UART service's frame key: inside an image sent over XMODEM it would act as a frame (docs/buffee/BOOT_STAGES.md)
        sys.exit("%s: holds the frame key BUF![ at offset %d: an image sent over the UART must not" % (a.input, data.index(b"BUF![")))
    open(a.output, "wb").write(slot(a.kind, data, a.iface, a.build))


if __name__ == "__main__":
    sys.exit(main())
