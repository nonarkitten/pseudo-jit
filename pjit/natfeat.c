/// @file natfeat.c
/// @brief Native Features: how guest code asks PJIT and its platform for services. The interface is ARAnyM's NatFeats (Laurent Vogel's "Native features
///        proposal", the interface Hatari and EmuTOS use too), implemented from its description; none of their code is used.
///
/// Two words that every 680x0 takes as illegal (a MOVEQ with bit 8 set) are its instructions, both called like a C function (the first long on the stack, a
/// return address, is skipped; the result is in D0):
///   $7300  NF_ID:   the null-ended name at SP+4 -> the feature's ID, 0 if there is no such feature (names are compared without regard to case)
///   $7301  NF_CALL: the ID at SP+4 plus a sub-function number in its low 20 bits, the arguments from SP+8 -> the function's result
/// An ID is (index + 1) << 20. A feature that only supervisor code may call takes a privilege violation when user code calls it, as ARAnyM's do. Nothing but
/// D0 changes, the flags included. The runtime (pjit_i_natfeat, runtime.s) calls pjit_natfeat() with the guest stopped between two instructions.
///
/// The basic set is here; a platform adds its own features with pjit_platform_natfeats() and names itself with pjit_platform_name(). The rules every feature
/// keeps (versions, sub-functions only added) are in docs/design/NATFEATS.md.
#include "natfeat.h"
#include "mem_be.h"
#include "pjit.h"
#include "pjit_libc.h"
#include <stdint.h>

#define NF_SHIFT    20
#define NF_SUB_MASK ((1u << NF_SHIFT) - 1)

static uint32_t nf_name(uint32_t sub, uint32_t args);
static uint32_t nf_version(uint32_t sub, uint32_t args);
static uint32_t nf_stderr(uint32_t sub, uint32_t args);
static uint32_t pjit_clock(uint32_t sub, uint32_t args);

static const pjit_natfeat_t basic[] = {
    {"NF_NAME", 0, nf_name},
    {"NF_VERSION", 0, nf_version},
    {"NF_STDERR", 0, nf_stderr},
    {"PJIT_CLOCK", 0, pjit_clock},
};
#define NBASIC (sizeof basic / sizeof basic[0])

__attribute__((weak)) const pjit_natfeat_t *pjit_platform_natfeats(uint32_t *n) {
    *n = 0;
    return 0;
}
__attribute__((weak)) const char *pjit_platform_name(void) {
    return "PJIT";
}

/// The feature with this index (basic set first, then the platform's), or 0.
static const pjit_natfeat_t *feature(uint32_t i) {
    uint32_t n;
    const pjit_natfeat_t *p = pjit_platform_natfeats(&n);

    if (i < NBASIC) return &basic[i];
    return i - NBASIC < n ? &p[i - NBASIC] : 0;
}

static int lower(int c) {
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

/// The ID of a feature by its name, for host code (a test's harness that hands a guest program its IDs): 0 if there is none.
uint32_t pjit_natfeat_find(const char *name) {
    for (uint32_t i = 0;; i++) {
        const pjit_natfeat_t *f = feature(i);
        uint32_t k = 0;

        if (!f) return 0;
        while (lower(name[k]) == lower(f->name[k]) && name[k]) k++;
        if (!name[k] && !f->name[k]) return (i + 1) << NF_SHIFT;
    }
}

/// NF_ID: the ID of the feature named by the string at `name`.
static uint32_t find(uint32_t name) {
    for (uint32_t i = 0;; i++) {
        const pjit_natfeat_t *f = feature(i);
        uint32_t k = 0;

        if (!f) return 0;
        for (; k < 64; k++) {
            int c = read_BE_byte(name + k);
            if (lower(c) != lower(f->name[k])) break;
            if (!c) return (i + 1) << NF_SHIFT;
        }
    }
}

/// The pair runtime.s takes back: r0 the value for D0, r1 0 or a vector. A uint64_t is returned in r0 and r1, its low word in r0 little-endian and its high
/// word big-endian (AAPCS).
static inline uint64_t r0_r1(uint32_t r0, uint32_t r1) {
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return (uint64_t)r0 << 32 | r1;
#else
    return (uint64_t)r1 << 32 | r0;
#endif
}

uint64_t pjit_natfeat(uint32_t call, uint32_t sp, uint32_t supervisor) {
    uint32_t arg = read_BE_long(sp + 4), id = arg;
    const pjit_natfeat_t *f;

    if (!call) return r0_r1(find(arg), 0);
    f = (id >> NF_SHIFT) ? feature((id >> NF_SHIFT) - 1) : 0;
    if (!f) return r0_r1(0, 0);
    if (f->super && !supervisor) return r0_r1(0, PRIV);
    return r0_r1(f->call(id & NF_SUB_MASK, sp + 8), 0);
}

/// A string from the host into a guest buffer of `size` bytes, truncated and null-ended; returns its full length.
uint32_t pjit_natfeat_put_string(const char *s, uint32_t buf, uint32_t size) {
    uint32_t n = 0;

    for (; s[n]; n++)
        if (n + 1 < size) write_BE_byte(buf + n, (uint8_t)s[n]);
    if (size) write_BE_byte(buf + (n < size ? n : size - 1), 0);
    return n;
}

/// NF_NAME: 0 = getName(buffer, size), 1 = getFullName(buffer, size): the length before truncation.
static uint32_t nf_name(uint32_t sub, uint32_t args) {
    if (sub > 1) return 0;
    return pjit_natfeat_put_string(sub ? pjit_platform_name() : "PJIT", read_BE_long(args), read_BE_long(args + 4));
}

/// NF_VERSION: the version of the interface, 1.0.
static uint32_t nf_version(uint32_t sub, uint32_t args) {
    (void)args;
    return sub ? 0 : 0x00010000u;
}

/// PJIT_CLOCK: 0 = the version (2), 1 = the clock's frequency in Hz, 2 = its count, the low 32 bits (a Cortex-A8's cycle counter, or the generic timer).
static uint32_t pjit_clock(uint32_t sub, uint32_t args) {
    (void)args;
    return sub == 0 ? 2 : sub == 1 ? pjit_clock_hz() : sub == 2 ? pjit_clock_count() : 0;
}

/// NF_STDERR: 0 = output(string) on the console; the characters written.
static uint32_t nf_stderr(uint32_t sub, uint32_t args) {
    uint32_t s = read_BE_long(args), n = 0;

    if (sub) return 0;
    for (int c; n < 4096 && (c = read_BE_byte(s + n)); n++) pjit_console_putc((char)c);
    return n;
}
