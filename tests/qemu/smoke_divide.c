/// @file smoke_divide.c
/// @brief The division routines of platform/divide.S against a reference: the 32-bit ones (called directly: on this A15 GCC divides 32 bits in hardware)
///        against UDIV / SDIV, the 64-bit ones (which GCC calls for C's / and % on 64-bit values) against a long division written here. Edge cases and
///        a pseudo-random sweep of both, signed and unsigned; in a big-endian build this also checks the order of the register pairs.
#include "pjit_libc.h"
#include <stdint.h>

extern void qemu_exit(void);

static void uidivmod(uint32_t n, uint32_t d, uint32_t *q, uint32_t *r) {
    register uint32_t r0 __asm__("r0") = n, r1 __asm__("r1") = d;
    __asm__ volatile("bl __aeabi_uidivmod" : "+r"(r0), "+r"(r1) : : "r2", "r3", "r12", "lr", "cc");
    *q = r0;
    *r = r1;
}

static void idivmod(int32_t n, int32_t d, int32_t *q, int32_t *r) {
    register int32_t r0 __asm__("r0") = n, r1 __asm__("r1") = d;
    __asm__ volatile("bl __aeabi_idivmod" : "+r"(r0), "+r"(r1) : : "r2", "r3", "r12", "lr", "cc");
    *q = r0;
    *r = r1;
}

static uint64_t ref_udiv64(uint64_t n, uint64_t d, uint64_t *rem) {
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        int top = (int)(r >> 63);
        r = r << 1 | (n >> i & 1);
        if (top || r >= d) {
            r -= d;
            q |= 1ull << i;
        }
    }
    *rem = r;
    return q;
}

static int bad;
static void fail(const char *what, uint64_t n, uint64_t d, uint64_t got_q, uint64_t got_r, uint64_t q, uint64_t r) {
    if (bad++ < 10)
        printf("%s: %08X%08X / %08X%08X gave %08X%08X rem %08X%08X, not %08X%08X rem %08X%08X\n", what, (unsigned)(n >> 32), (unsigned)n, (unsigned)(d >> 32),
            (unsigned)d, (unsigned)(got_q >> 32), (unsigned)got_q, (unsigned)(got_r >> 32), (unsigned)got_r, (unsigned)(q >> 32), (unsigned)q,
            (unsigned)(r >> 32), (unsigned)r);
}

static void check32(uint32_t n, uint32_t d) {
    if (!d) return;
    uint32_t q, r;
    uidivmod(n, d, &q, &r);
    if (q != n / d || r != n % d) fail("uidivmod", n, d, q, r, n / d, n % d);
    int32_t sn = (int32_t)n, sd = (int32_t)d, sq, sr;
    if (sn == INT32_MIN && sd == -1) return;
    idivmod(sn, sd, &sq, &sr);
    if (sq != sn / sd || sr != sn % sd) fail("idivmod", n, d, (uint32_t)sq, (uint32_t)sr, (uint32_t)(sn / sd), (uint32_t)(sn % sd));
}

static void check64(uint64_t n, uint64_t d) {
    if (!d) return;
    uint64_t r, q = ref_udiv64(n, d, &r);
    volatile uint64_t vn = n, vd = d; // (no folding: GCC calls __aeabi_uldivmod)
    uint64_t gq = vn / vd, gr = vn % vd;
    if (gq != q || gr != r) fail("uldivmod", n, d, gq, gr, q, r);
    int64_t sn = (int64_t)n, sd = (int64_t)d;
    if (sn == INT64_MIN && sd == -1) return;
    uint64_t an = sn < 0 ? -(uint64_t)sn : (uint64_t)sn, ad = sd < 0 ? -(uint64_t)sd : (uint64_t)sd, ar, aq = ref_udiv64(an, ad, &ar);
    int64_t sq = (sn < 0) != (sd < 0) ? -(int64_t)aq : (int64_t)aq, sr = sn < 0 ? -(int64_t)ar : (int64_t)ar;
    volatile int64_t vsn = sn, vsd = sd;
    int64_t gsq = vsn / vsd, gsr = vsn % vsd;
    if (gsq != sq || gsr != sr) fail("ldivmod", n, d, (uint64_t)gsq, (uint64_t)gsr, (uint64_t)sq, (uint64_t)sr);
}

int main(void) {
    printf("=== PJIT smoke test: the division routines (platform/divide.S) ===\n");
    static const uint32_t e32[] = {
        0, 1, 2, 3, 7, 10, 255, 256, 1000, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFE, 0xFFFFFFFF
    };
    static const uint64_t e64[] = {
        0, 1, 2, 3, 10, 0xFFFFFFFF, 0x100000000ull, 0x100000001ull, 0x7FFFFFFFFFFFFFFFull, 0x8000000000000000ull, 0x8000000000000001ull, 0xFFFFFFFFFFFFFFFEull,
        0xFFFFFFFFFFFFFFFFull, 1000000000000ull
    };
    int n32 = (int)(sizeof e32 / sizeof e32[0]), n64 = (int)(sizeof e64 / sizeof e64[0]), count = 0;
    for (int i = 0; i < n32; i++)
        for (int j = 0; j < n32; j++) {
            check32(e32[i], e32[j]);
            count++;
        }
    for (int i = 0; i < n64; i++)
        for (int j = 0; j < n64; j++) {
            check64(e64[i], e64[j]);
            count++;
        }
    uint64_t x = 0x9E3779B97F4A7C15ull;
    for (int i = 0; i < 20000; i++) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17; // xorshift64
        uint64_t y = x * 0x2545F4914F6CDD1Dull;
        check32((uint32_t)x, (uint32_t)y >> (y >> 59)); // divisors of every length
        check64(x, y >> (y >> 58));
        count += 2;
    }
    printf("%d divisions: %s\n", count, bad ? "FAIL" : "PASS");
    printf("%s\n", bad ? "FAIL" : "PASS");
    qemu_exit();
    return bad != 0;
}
