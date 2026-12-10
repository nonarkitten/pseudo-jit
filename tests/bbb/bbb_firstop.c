/// @file bbb_firstop.c
/// @brief What the first execution of code costs, interpreted and through the slot cache, measured by the guest (`make bbb-bbb_firstop`, or a Buffee bundle
/// with
///        ONBUFFEE=1). Every case is a chain of units, each starting with a stamp (NatFeats' PJIT_CLOCK through D7: D0 = the cycle counter) and MOVE.L
///        D0,(A0)+, so the gap between two stamps is one unit plus the entry into the next. Cases: the first instruction in a new 512-byte line; a new 16-byte
///        group (CLE) in a line already claimed; straight-line code run once (cycles per 68K instruction); a loop run once, for several iteration counts (the
///        time per iteration when the loop is new, against the time when it is warm). Each case runs interpreted, then through the cache cold (just flushed)
///        and warm (the same code again). A unit of nothing but the stamp and the branch is the baseline to subtract.
#include "bbb.h"
#include "blk.h"
#include "cp15.h"
#include "natfeat.h"
#include "pjit.h"
#include <stdint.h>

extern void emit_opcode_table(void);
static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));
static uint8_t scratch[0x2000] __attribute__((aligned(0x1000)));
static uint8_t code[(1 << 20)] __attribute__((aligned(1 << 19)));
static uint32_t stamp[4096 + 8];

static int hw;
static uint8_t *unit_at;
static void put(uint16_t v) {
    unit_at[hw * 2] = v >> 8;
    unit_at[hw * 2 + 1] = (uint8_t)v;
    hw++;
}
static const uint16_t body[] = {0xD481, 0x2611, 0x5284, 0xCA82, 0xE58E, 0x2483, 0xD681, 0x5483, 0x2A11, 0xBA84, 0x4A83, 0x4E71}; /* plain ALU and memory work */

enum { K_BASE, K_LINE, K_CLE, K_STRAIGHT, K_LOOP };
static const int loop_k[] = {1, 2, 4, 16, 64, 256};
enum { NK = sizeof loop_k / sizeof loop_k[0] };

/// unit k of a case: MOVE.L D7,-(A7) ; CLR.L -(A7) ; NF_CALL ; ADDQ.L #8,A7 ; MOVE.L D0,(A0)+ ; the case's work ; BRA.W to the next unit (TRAP #15 after the
/// last)
static int build(int kind, uint8_t *at, int n, int u) {
    int instrs = 0;
    for (int k = 0; k < n; k++) {
        unit_at = at + (uint32_t)k * u;
        hw = 0;
        put(0x2F07);
        put(0x42A7);
        put(0x7301);
        put(0x508F);
        put(0x20C0);
        if (kind == K_LINE || kind == K_CLE) {
            put(0xD481);
            instrs = 1;
        } /* ADD.L D1,D2 */
        if (kind == K_STRAIGHT) {
            int nb = (u - 14) / 2;
            for (int i = 0; i < nb; i++) put(body[i % 12]);
            instrs = nb;
        }
        if (kind == K_LOOP) {
            put(0x7600 | (uint8_t)(loop_k[k % NK] - 1));
            put(0xD481);
            put(0x51CB);
            put(0xFFFC);
        } /* MOVEQ #k-1,D3 ; ADD.L D1,D2 ; DBRA D3,*-2 */
        if (k == n - 1) {
            put(0x4E4F);
            put(0x4E71);
        } else {
            put(0x6000);
            put((uint16_t)(u - hw * 2));
        } /* the displacement is from the word after the opcode */
    }
    return instrs;
}

static void regs(void) {
    for (int i = 0; i < 8; i++) pjit_set_dn(i, 0x20 + i);
    pjit_set_dn(7, pjit_natfeat_find("PJIT_CLOCK") + 2);
    for (int i = 0; i < 7; i++) pjit_set_an(i, (uint32_t)scratch + 0x800);
    pjit_set_an(0, (uint32_t)stamp);
    pjit_set_an(7, (uint32_t)scratch + 0xC00);
    pjit_set_sr(0x2000);
}

static void sort(uint32_t *a, int n) {
    for (int gap = n / 2; gap > 0; gap /= 2)
        for (int i = gap; i < n; i++) {
            uint32_t t = a[i];
            int j = i;
            while (j >= gap && a[j - gap] > t) {
                a[j] = a[j - gap];
                j -= gap;
            }
            a[j] = t;
        }
}
static uint32_t sw(uint32_t v) {
    return BE32(v);
}

static uint32_t gap[4096 + 8], sel[4096 + 8];
/// runs the chain once; gap[i] = stamp[i+1] - stamp[i]
static int run(uint8_t *at, int n) {
    for (int i = 0; i < n + 2; i++) stamp[i] = 0;
    regs();
    uint32_t t0 = pjit_blk.n_translated, r0 = pjit_blk.n_route, b0 = pjit_blk.tier_builds, rb0 = pjit_blk.tier_rebuilds;
    uint32_t e0[4];
    for (int e = 0; e < 4; e++) e0[e] = bbb_pmu_event(e);
    uint32_t v = pjit_run((uint16_t *)at);
    uint32_t ed[4];
    for (int e = 0; e < 4; e++) ed[e] = bbb_pmu_event(e) - e0[e];
    printf("[PMU]    per unit: %u ARM instructions, %u L1I misses, %u L1D misses, %u mispredicted branches\n", ed[0] / (unsigned)n, ed[1] / (unsigned)n,
        ed[2] / (unsigned)n, ed[3] / (unsigned)n);
    printf("[TIER]   blocks translated %u, block router entries %u, builds %u -> %u, rebuilds %u -> %u, pause %u\n", (unsigned)(pjit_blk.n_translated - t0),
        (unsigned)(pjit_blk.n_route - r0), (unsigned)b0, (unsigned)pjit_blk.tier_builds, (unsigned)rb0, (unsigned)pjit_blk.tier_rebuilds,
        (unsigned)pjit_blk.tier_pause);
    if (v != TRAP15) printf("[FIRST] pjit_run returned %X\n", (unsigned)v);
    for (int i = 0; i + 1 < n; i++) gap[i] = sw(stamp[i + 1]) - sw(stamp[i]);
    return n - 1;
}

/// the median and the 90th percentile of the gaps whose index is i0 mod step
static void stats(int m, int i0, int step, uint32_t *med, uint32_t *p90) {
    int c = 0;
    for (int i = i0; i < m; i += step) sel[c++] = gap[i];
    sort(sel, c);
    *med = sel[c / 2];
    *p90 = sel[c * 9 / 10];
}

static const char *const mode_name[3] = {"interpreted", "cache, cold", "cache, warm"};
static void set_mode(int mode, uint8_t *at, int bytes) {
    if (mode == 0) pjit_translate_from(0xFFFFFFFFu);
    else
        pjit_translate_from(XLAT_FROM_DEFAULT);
    if (mode < 2) {
        CP15DCacheCleanFlushBuff((uint32_t)at, (uint32_t)bytes);
        CP15ICacheFlush();
        pjit_cache_flush();
    }
}

int main(void) {
    printf("=== the first execution of code: interpreted and through the slot cache ===\n");
    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
    cpu->trap_exit_mask = 0x8000;
    emit_opcode_table();
    {
        static const uint8_t events[4] = {PMU_INSTR, PMU_L1I_MISS, PMU_L1D_MISS, PMU_BR_MISPRED};
        bbb_pmu_start(events);
    }
    uint8_t *P = code + 0x1000;
    static const struct {
        int kind, n, u;
        const char *name;
    } cases[] = {
        {K_BASE, 400, 16, "baseline: the stamp and the branch"},
        {K_LINE, 400, 512, "1 instruction, each unit in a new line"},
        {K_CLE, 1024, 16, "1 instruction, each unit in a new CLE"},
        {K_STRAIGHT, 400, 268, "straight-line code, 127 instructions"},
        {K_STRAIGHT, 64, 268, "the same, 64 units (the slots fit the L2)"},
        {K_STRAIGHT, 8, 268, "the same, 8 units (the slots fit the L1I)"},
        {K_LOOP, 600, 64, "a loop: MOVEQ ; ADD.L ; DBRA, k iterations"},
    };
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        int instrs = build(cases[c].kind, P, cases[c].n, cases[c].u);
        int bytes = cases[c].n * cases[c].u;
        for (int mode = 0; mode < 3; mode++) {
            set_mode(mode, P, bytes);
            int m = run(P, cases[c].n);
            uint32_t med, p90;
            if (cases[c].kind == K_LOOP) {
                printf("[FIRST] %-44s %-12s", cases[c].name, mode_name[mode]);
                for (int k = 0; k < NK; k++) {
                    stats(m, k, NK, &med, &p90);
                    printf(" k=%d %u", loop_k[k], med);
                } /* gap i holds unit i's loop */
                printf("\n");
                continue;
            }
            if (cases[c].kind == K_CLE) {
                uint32_t lmed, lp90;
                stats(m, 31, 32, &lmed, &lp90); /* the gap into the first unit of each line */
                stats(m, 0, 1, &med, &p90);
                printf("[FIRST] %-44s %-12s p50 %6u p90 %6u | into a new line p50 %6u\n", cases[c].name, mode_name[mode], med, p90, lmed);
                continue;
            }
            stats(m, 0, 1, &med, &p90);
            printf("[FIRST] %-44s %-12s p50 %6u p90 %6u", cases[c].name, mode_name[mode], med, p90);
            if (cases[c].kind == K_STRAIGHT) printf(" | %u.%u cycles per instruction", med / instrs, (med * 10 / instrs) % 10);
            printf("\n");
        }
    }
    printf("PASS\n");
    return 0;
}
