/*
 * byteorder.h -- conversions between the CPU's byte order and the three orders memory holds.
 *
 * The CPU runs one byte order throughout (the compiler's: __BYTE_ORDER__). What is in memory is in one of three:
 *   - big-endian: the guest's memory and every value the guest's code reads or writes (D0-D7, SR, the stack pointers' shadows, anything
 *     translated code loads), and the tables built for that code. BE32 / BE16 convert.
 *   - little-endian: the SoC's registers and what is shared with the bootloader, which is little-endian. LE32 / LE16 convert.
 *   - code: an ARM instruction is little-endian in memory in either build (a BE8 image stores code little-endian). INSN(x) is the instruction x
 *     as a 32-bit load of code reads it, so code that copies instructions loads and stores them unchanged, and code that inspects or makes one
 *     compares and combines with INSN(...) constants; the swap is folded into the constant.
 * Each is a byte swap in one build and nothing in the other. A constant argument folds at compile time.
 * LE32_AT / LE16_AT name the little-endian word or halfword at an address (a SoC register, a field the bootloader wrote) as a volatile lvalue that
 * converts as it is read and written: `LE32_AT(r) |= 1u << 7` is one load, one ORR and one store in either build, the swap folded into the constant
 * where it can be (GCC's scalar storage order).
 */
#ifndef BYTEORDER_H
#define BYTEORDER_H

#include <stdint.h>

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define BE32(x) ((uint32_t)(x))
#define BE16(x) ((uint16_t)(x))
#define LE32(x) __builtin_bswap32(x)
#define LE16(x) __builtin_bswap16(x)
#define INSN(x) __builtin_bswap32(x)
#else
#define BE32(x) __builtin_bswap32(x)
#define BE16(x) __builtin_bswap16(x)
#define LE32(x) ((uint32_t)(x))
#define LE16(x) ((uint16_t)(x))
#define INSN(x) ((uint32_t)(x))
#endif

#ifdef __clang__
#define LE_ORDER /* (clang has no scalar storage order: only little-endian host programs are built with it) */
#else
#define LE_ORDER __attribute__((scalar_storage_order("little-endian")))
#endif
struct LE_ORDER le32_at {
    uint32_t v;
};
struct LE_ORDER le16_at {
    uint16_t v;
};
#define LE32_AT(a) (((volatile struct le32_at *)(a))->v)
#define LE16_AT(a) (((volatile struct le16_at *)(a))->v)

#endif
