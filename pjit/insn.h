/// @file insn.h
/// @brief ARM instructions held as data, in either byte order: making them, patching them, reading their fields.
///
/// Code is little-endian in memory in either build (a big-endian image is linked BE8), so a 32-bit load of the instruction x reads INSN(x) (byteorder.h):
/// x itself in a little-endian build, x byte-reversed in a big-endian one. INSN is its own inverse. Code that copies instructions loads and stores the
/// words as they are; code that makes, patches or tests one works on the word as loaded, with the byte order folded into its constants and field
/// positions, so that it costs nothing in either build:
///   - a constant or a mask is written INSN(...): `(w & INSN(0x0FFF0FF0)) == INSN(0x01A00000)` is a `mov rd, rm`;
///   - a field inside one byte (a register number, the condition, a bit, an 8-bit immediate) stays whole when the bytes are reversed, its byte moved to the
///   other end of the
///     word (IPOS): IFIELD reads it, IPUT makes it, and RD / RN / RM / RS / COND name the usual ones;
///   - a wider immediate is split by the reversal: IMM12 / IMM16 / IMM24 / IMM8HL make it and IMM12_OF / IMM8HL_OF read it, with one `rev` in a
///     big-endian build (as cheap as placing or gathering the pieces), none for a constant; a value below 256 is a field of the low byte (IMM8).
/// A decoder that reads many fields of each word (the scheduler, blksched.c) works on the instruction itself, INSN of the word it loaded.
#ifndef INSN_H
#define INSN_H

#include "byteorder.h"
#include <stdint.h>

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define IPOS(lo) ((lo) ^ 24) /* bit lo of an instruction, in the word as loaded (lo inside one byte) */
#else
#define IPOS(lo) (lo)
#endif
#define IFIELD(w, lo, n) ((w) >> IPOS(lo) & ((1u << (n)) - 1)) /* the n-bit field at bit lo of the loaded word w */
#define IPUT(v, lo)      ((uint32_t)(v) << IPOS(lo))           /* v as the field at bit lo */

#define RD(r)      IPUT(r, 12)
#define RN(r)      IPUT(r, 16)
#define RM(r)      IPUT(r, 0)
#define RS(r)      IPUT(r, 8)
#define COND(c)    IPUT(c, 28)
#define RD_OF(w)   IFIELD(w, 12, 4)
#define RN_OF(w)   IFIELD(w, 16, 4)
#define RM_OF(w)   IFIELD(w, 0, 4)
#define COND_OF(w) IFIELD(w, 28, 4)

/* immediates: v must fit, but for IMM24 (a branch offset, negative too) */
#define IMM8(v)      IPUT(v, 0)                                                      /* below 256: the low byte, whole (free) */
#define IMM12(v)     INSN((uint32_t)(v))                                             /* a data-processing operand (rotation, byte) or an ldr / str offset */
#define IMM16(v)     INSN(((uint32_t)(v) & 0xF000u) << 4 | ((uint32_t)(v) & 0xFFFu)) /* movw / movt */
#define IMM24(v)     INSN((uint32_t)(v) & 0x00FFFFFFu)                               /* a branch's offset in words */
#define IMM8HL(v)    INSN(((uint32_t)(v) & 0xF0u) << 4 | ((uint32_t)(v) & 15u))      /* the halfword forms' offset, in two nibbles */
#define IMM12_OF(w)  (INSN(w) & 0xFFFu)
#define IMM8HL_OF(w) ((INSN(w) & 15u) | (INSN(w) >> 4 & 0xF0u))

#endif
