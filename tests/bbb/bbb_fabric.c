/// @file bbb_fabric.c
/// @brief Does a faster interconnect make the DDR faster? L3F (CORE_CLKOUTM4, the clock of the L3 interconnect, about 200 MHz) is the core DPLL's output
/// divided by M4;
///        the TRM allows M4 to change with the DPLL locked. For M4 = 10, 9, 8, 7 and 6 (L3F about 200, 222, 250, 286 and 333 MHz) this measures what the CPU
///        sees of the DDR:
///          latency: dependent loads over the 64-byte lines of 64 KB in a random order, the region cleaned and invalidated first, so every access is a line
///          fill from
///                   the DDR through the L2 (cycles per access over an L1 hit);
///          stream:  reads of 4 MB, one word per 64-byte line in order (the L2's prefetcher and the DDR's bursts at work), cycles per line.
///        Then, at the clock as it was, how much of a stream's cost a PLD some lines ahead hides, and whether four misses can be in flight at once.
///        M4 goes back to what it was at the start before the program returns, and each line is printed before the next divider is tried. The PRU-ICSS also
///        runs on L3F and the GPMC on half of it: on a Buffee nothing here touches the Amiga's bus, and nothing may until M4 is back.
#include "bbb.h"
#include "pjit_libc.h"
#include <stdint.h>
#ifdef ON_BUFFEE
#include "buffee.h"
#define CM_DIV_M4_DPLL_CORE LE32_AT(BUFFEE_IO(0x44E00480u))
#define CM_CLKSEL_DPLL_CORE LE32_AT(BUFFEE_IO(0x44E00468u))
#else
#define CM_DIV_M4_DPLL_CORE LE32_AT(0x44E00480u)
#define CM_CLKSEL_DPLL_CORE LE32_AT(0x44E00468u)
#endif

#define LINES  1024 // 64 KB of 64-byte lines
#define SMALL  256  // 16 KB: stays in the L1
#define STREAM (4u << 20)

static uint16_t perm[LINES], perm_small[LINES];
static uint8_t region[LINES * 64] __attribute__((aligned(4096)));
static uint8_t big[STREAM] __attribute__((aligned(4096)));
static volatile uint32_t sink;
static uint32_t base_cycles;

static void shuffle(uint16_t *p, unsigned n, unsigned mod, uint32_t seed) {
    for (unsigned i = 0; i < n; i++) p[i] = i % mod;
    for (unsigned i = n - 1; i > 0; i--) {
        seed = seed * 1103515245u + 12345u;
        unsigned j = (seed >> 8) % (i + 1);
        uint16_t t = p[i];
        p[i] = p[j];
        p[j] = t;
    }
}

static uint32_t pass(const volatile uint8_t *base, const uint16_t *p, uint32_t n) {
    uint32_t v = 0;
    uint32_t t0 = bbb_pmu_cycles();
    __asm__ volatile("1: ldrh r3, [%[p]], #2\n"
                     "   and  r2, %[v], #0\n"
                     "   add  r3, r2, r3, lsl #6\n"
                     "   ldr  %[v], [%[b], r3]\n"
                     "   subs %[n], %[n], #1\n"
                     "   bne  1b\n"
        : [v] "+r"(v), [p] "+r"(p), [n] "+r"(n)
        : [b] "r"(base)
        : "r2", "r3", "cc", "memory");
    uint32_t t1 = bbb_pmu_cycles();
    sink += v;
    return t1 - t0;
}

static void clean_inv(const volatile void *a, uint32_t len) {
    for (uint32_t x = (uint32_t)a & ~63u; x < (uint32_t)a + len; x += 64) __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" ::"r"(x)); // DCCIMVAC
    __asm__ volatile("dsb\n isb" ::: "memory");
}

/// line-fill latency in cycles x 100 per access
static int32_t latency(void) {
    int32_t best = 0x7FFFFFFF;
    for (int k = 0; k < 3; k++) {
        clean_inv(region, sizeof region);
        int32_t c = ((int32_t)pass(region, perm, LINES) - (int32_t)base_cycles) * 100 / LINES;
        if (c < best) best = c;
    }
    return best;
}

/// streaming reads: cycles x 100 per 64-byte line
static int32_t stream(void) {
    int32_t best = 0x7FFFFFFF;
    for (int k = 0; k < 3; k++) {
        clean_inv(big, STREAM);
        uint32_t t0 = bbb_pmu_cycles(), s = 0;
        for (uint32_t i = 0; i < STREAM; i += 64) s += *(volatile uint32_t *)&big[i];
        uint32_t t1 = bbb_pmu_cycles();
        sink += s;
        int32_t c = (int32_t)((uint64_t)(t1 - t0) * 100 / (STREAM / 64));
        if (c < best) best = c;
    }
    return best;
}

/// the same stream with help, at the clock as it was: a PLD `ahead` lines in front of each load (ahead 0: none), (ahead -1) four loads of four lines issued
/// before any of their values is used, or (ahead -2) four PLDs 8 to 11 lines ahead, then four loads. Cycles x 100 per 64-byte line.
static int32_t stream_with(int ahead) {
    int32_t best = 0x7FFFFFFF;
    for (int k = 0; k < 3; k++) {
        clean_inv(big, STREAM);
        const uint8_t *p = big, *end = big + STREAM;
        uint32_t s = 0, t0 = bbb_pmu_cycles();
        if (ahead == -2)
            __asm__ volatile("1: pld [%[p], #512]\n pld [%[p], #576]\n pld [%[p], #640]\n pld [%[p], #704]\n"
                             "   ldr r0, [%[p]]\n add %[s], %[s], r0\n ldr r1, [%[p], #64]\n add %[s], %[s], r1\n"
                             "   ldr r2, [%[p], #128]\n add %[s], %[s], r2\n ldr r3, [%[p], #192]\n add %[s], %[s], r3\n"
                             "   add %[p], %[p], #256\n cmp %[p], %[e]\n blo 1b\n"
                : [p] "+r"(p), [s] "+r"(s)
                : [e] "r"(end)
                : "r0", "r1", "r2", "r3", "cc", "memory");
        else if (ahead < 0)
            __asm__ volatile("1: ldr r0, [%[p]]\n ldr r1, [%[p], #64]\n ldr r2, [%[p], #128]\n ldr r3, [%[p], #192]\n"
                             "   add %[s], %[s], r0\n add %[s], %[s], r1\n add %[s], %[s], r2\n add %[s], %[s], r3\n"
                             "   add %[p], %[p], #256\n cmp %[p], %[e]\n blo 1b\n"
                : [p] "+r"(p), [s] "+r"(s)
                : [e] "r"(end)
                : "r0", "r1", "r2", "r3", "cc", "memory");
        else if (ahead > 0)
            __asm__ volatile("1: pld [%[p], %[d]]\n ldr r0, [%[p]], #64\n add %[s], %[s], r0\n cmp %[p], %[e]\n blo 1b\n"
                : [p] "+r"(p), [s] "+r"(s)
                : [e] "r"(end), [d] "r"(ahead * 64)
                : "r0", "cc", "memory");
        else
            __asm__ volatile("1: ldr r0, [%[p]], #64\n add %[s], %[s], r0\n cmp %[p], %[e]\n blo 1b\n"
                : [p] "+r"(p), [s] "+r"(s)
                : [e] "r"(end)
                : "r0", "cc", "memory");
        uint32_t t1 = bbb_pmu_cycles();
        sink += s;
        int32_t c = (int32_t)((uint64_t)(t1 - t0) * 100 / (STREAM / 64));
        if (c < best) best = c;
    }
    return best;
}

/// L3F = CLKDCOLDO / m4, the DPLL locked; 0, or -1 when the divider change was not acknowledged (DIVCHACK, bit 5, toggles)
static int set_m4(uint32_t m4) {
    uint32_t v = CM_DIV_M4_DPLL_CORE, ack = v & 0x20;
    if ((v & 0x1F) == m4) return 0;
    CM_DIV_M4_DPLL_CORE = (v & ~0x1Fu) | m4;
    for (uint32_t t = bbb_pmu_cycles(); bbb_pmu_cycles() - t < 1000000u;)
        if ((CM_DIV_M4_DPLL_CORE & 0x20) != ack) return 0;
    return -1;
}

int main(void) {
    static const uint32_t m4s[] = {10, 9, 8, 7, 6};
    uint32_t was = CM_DIV_M4_DPLL_CORE & 0x1F, sel = CM_CLKSEL_DPLL_CORE;
    uint32_t mult = (sel >> 8) & 0x7FF, div = (sel & 0x7F) + 1; // CLKDCOLDO = 2 x 24 MHz x M / N
    uint32_t dco_khz = 48000u * mult / div;
    int ok = 1;

    printf("=== the interconnect clock (L3F) against the DDR as the CPU sees it ===\n");
    printf("[CORE] DPLL M %u N %u: CLKDCOLDO %u kHz; M4 %u at the start (L3F %u kHz)\n", (unsigned)mult, (unsigned)div, (unsigned)dco_khz, (unsigned)was,
        (unsigned)(dco_khz / was));
    shuffle(perm, LINES, LINES, LINES);
    shuffle(perm_small, LINES, SMALL, 2);
    for (unsigned i = 0; i < sizeof region; i += 4) *(uint32_t *)&region[i] = 0;
    for (unsigned i = 0; i < sizeof big; i += 4) *(uint32_t *)&big[i] = i;
    pass(region, perm_small, LINES);
    base_cycles = pass(region, perm_small, LINES);
    for (unsigned k = 0; k < sizeof m4s / sizeof m4s[0]; k++) {
        if (set_m4(m4s[k])) {
            printf("[L3F] M4 %u: the divider change was not acknowledged; stopping\n", (unsigned)m4s[k]);
            ok = 0;
            break;
        }
        int32_t l = latency(), s = stream();
        printf("[L3F] M4 %2u (%6u kHz): DDR line fill %4d.%02d cycles per access, streaming read %4d.%02d cycles per 64-byte line\n", (unsigned)m4s[k],
            (unsigned)(dco_khz / m4s[k]), (int)(l / 100), (int)(l % 100), (int)(s / 100), (int)(s % 100));
    }
    if (set_m4(was)) {
        printf("[L3F] M4 %u could not be put back\nFAIL\n", (unsigned)was);
        return 0;
    }
    printf("[L3F] M4 back to %u\n", (unsigned)(CM_DIV_M4_DPLL_CORE & 0x1F));
    static const int how[] = {0, 2, 4, 8, 16, -1, -2};
    for (unsigned k = 0; k < sizeof how / sizeof how[0]; k++) {
        int32_t c = stream_with(how[k]);
        if (how[k] == -2) printf("[STREAM] four PLDs 8-11 lines ahead, then four loads: %4d.%02d cycles per line\n", (int)(c / 100), (int)(c % 100));
        else if (how[k] < 0)
            printf("[STREAM] four loads of four lines before any is used: %4d.%02d cycles per line\n", (int)(c / 100), (int)(c % 100));
        else if (how[k])
            printf("[STREAM] PLD %2d lines ahead: %4d.%02d cycles per line\n", how[k], (int)(c / 100), (int)(c % 100));
        else
            printf("[STREAM] in order, each value used at once: %4d.%02d cycles per line\n", (int)(c / 100), (int)(c % 100));
    }
    printf("%s\n", ok ? "PASS" : "FAIL");
    return 0;
}
