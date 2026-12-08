/// @file bbb_sram.c
/// @brief What a cache-line fill costs from each memory the runtime could live in, on the Cortex-A8 (docs/PLAN.md, "The runtime in on-chip RAM"): the DDR, the L2,
///        and, on a Buffee (`make ONBUFFEE=1`), the CPU's own SRAM (0x402F0000) and OCMC0 (0x40300000), each mapped three ways: L1 and L2 (inner and outer
///        write-back), L1 only (inner write-back, outer non-cacheable: TEX 100, C 0, B 1) and not cacheable. Every access is a load whose address depends on the
///        previous load's value, over the 64-byte lines of a 64 KB region (63 KB of the CPU's SRAM, whose first KB is the ROM's) in a random order, so nothing overlaps; the cycles of the same loop over 16 KB that stays
///        in the L1 are subtracted, so each figure is the latency of one access.
///          cold: the region cleaned and invalidated by address first: every access is a fill from the memory itself;
///          warm: the region read twice, then the L1 refilled with another 64 KB: an access is an L2 hit where the L2 kept the region, a fill where it did not.
///        The on-chip RAM is only read (the bootloader lives there); its two megabytes of the I/O mapping are switched to each policy and back.
#include <stdint.h>
#include "pjit_libc.h"
#include "bbb.h"
#ifdef ON_BUFFEE
#include "buffee.h"
#endif

#define LINES  1024                    // 64 KB of 64-byte lines
#define SMALL  256                     // 16 KB: stays in the L1

static uint16_t perm[LINES], perm_small[LINES];
static uint8_t region[LINES * 64] __attribute__((aligned(4096)));
static uint8_t evict[LINES * 64] __attribute__((aligned(4096)));
static volatile uint32_t sink;

static void shuffle(uint16_t *p, unsigned n, unsigned mod, uint32_t seed)
{
    for (unsigned i = 0; i < n; i++) p[i] = i % mod;
    for (unsigned i = n - 1; i > 0; i--) {
        seed = seed * 1103515245u + 12345u;
        unsigned j = (seed >> 8) % (i + 1);
        uint16_t t = p[i]; p[i] = p[j]; p[j] = t;
    }
}

/// One pass: n loads, each address = base + 64 * perm[i] + (the previous value & 0).
static uint32_t pass(const volatile uint8_t *base, const uint16_t *p, uint32_t n)
{
    uint32_t v = 0;
    uint32_t t0 = bbb_pmu_cycles();
    __asm__ volatile(
        "1: ldrh r3, [%[p]], #2\n"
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

static void clean_inv(const volatile void *a, uint32_t len)
{
    for (uint32_t x = (uint32_t)a & ~63u; x < (uint32_t)a + len; x += 64) __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" ::"r"(x));   // DCCIMVAC
    __asm__ volatile("dsb\n isb" ::: "memory");
}

static void refill_l1(void)
{
    for (int k = 0; k < 2; k++)
        for (unsigned i = 0; i < sizeof evict; i += 64) sink += *(volatile uint32_t *)&evict[i];
}

static uint32_t base_cycles;

/// cold and warm latency of a region of n lines, in cycles per access
static void measure(const char *name, const volatile uint8_t *r, uint32_t n)
{
    shuffle(perm, n, n, n);
    clean_inv(r, n * 64);
    uint32_t cold = pass(r, perm, n);
    pass(r, perm, n);
    pass(r, perm, n);
    refill_l1();
    uint32_t warm = pass(r, perm, n);
    int32_t c = ((int32_t)cold - (int32_t)base_cycles * (int32_t)n / LINES) * 100 / (int32_t)n;
    int32_t w = ((int32_t)warm - (int32_t)base_cycles * (int32_t)n / LINES) * 100 / (int32_t)n;
    printf("[LAT] %-34s cold %4d.%02d   warm %4d.%02d cycles per access\n", name, c / 100, c % 100, w / 100, w % 100);
}

#ifdef ON_BUFFEE
static volatile uint32_t *pte_of(uint32_t va)
{
    uint32_t ttb;
    __asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(ttb));
    return (volatile uint32_t *)BUFFEE_DDR(ttb & ~0x3FFFu) + (va >> 20);
}

static void set_pte(volatile uint32_t *pte, uint32_t v)
{
    *pte = v;
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 1\n dsb" ::"r"(pte) : "memory");          // DCCMVAC: the table walk reads memory
    __asm__ volatile("mcr p15, 0, %0, c8, c7, 0\n dsb\n isb" ::"r"(0) : "memory");       // TLBIALL
}

static void onchip(const char *name, uint32_t pa, uint32_t n)
{
    static const struct { const char *how; uint32_t attr; } pol[] = {
        { "L1 + L2 (TEX 001, C, B)", 0x1C0Eu },                     // inner and outer write-back, write-allocate
        { "L1 only (TEX 100, B)", 0x4C06u },                        // inner write-back write-allocate, outer non-cacheable
        { "not cacheable (TEX 001)", 0x1C02u },
    };
    uint32_t va = BUFFEE_IO(pa);
    volatile uint32_t *pte = pte_of(va);
    uint32_t was = *pte;
    for (unsigned k = 0; k < sizeof pol / sizeof pol[0]; k++) {
        char label[64];
        snprintf(label, sizeof label, "%s, %s", name, pol[k].how);
        set_pte(pte, (pa & 0xFFF00000u) | pol[k].attr | 0x10u);      // execute-never
        measure(label, (const volatile uint8_t *)va, n);
        clean_inv((const volatile void *)va, n * 64);
    }
    set_pte(pte, was);
}
#endif

int main(void)
{
    uint32_t aux;
    printf("=== cache-line fill latency (Cortex-A8, PMU cycles) ===\n");
    __asm__ volatile("mrc p15, 1, %0, c9, c0, 2" : "=r"(aux));
    printf("[L2] auxiliary control register %08X\n", aux);
    shuffle(perm_small, LINES, SMALL, 2);
    for (unsigned i = 0; i < sizeof region; i += 4) { *(uint32_t *)&region[i] = 0; *(uint32_t *)&evict[i] = 0; }
    pass(region, perm_small, LINES);
    base_cycles = pass(region, perm_small, LINES);
    printf("[LAT] the L1 loop itself: %u cycles per access (subtracted below)\n", (unsigned)(base_cycles / LINES));
    measure("DDR, L1 + L2", region, LINES);
#ifdef ON_BUFFEE
    onchip("CPU SRAM", 0x402F0400u, 1008);                          // (its first KB is the ROM's: reading it is an external abort)
    onchip("OCMC0", 0x40300000u, LINES);
#endif
    printf("PASS\n");
    return 0;
}
