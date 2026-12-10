/// @file bbb_stream.c
/// @brief Guest loops that walk memory, over 1 MB (four times the L2: every line comes from the DDR) and over 64 KB (in the L2 after the first pass):
///          copy: MOVE.L (A0)+,(A1)+ ; SUBQ.L #1,D0 ; BNE.S copy
///          sum:  ADD.L (A0)+,D1 ; SUBQ.L #1,D0 ; BNE.S sum
///        Each loop is run once to translate and warm it, then timed (cycles per 64-byte line of the source); the copy is compared with its source and the
///        sum with the host's. The case for a PLD in a block that loops over (An)+ (docs/PLAN.md): the A8 keeps one fill in flight per load that misses,
///        and a PLD a few lines ahead adds a second (tests/bbb/bbb_fabric.c).
///        `make ONBUFFEE=1 ... build/<variant>/buffee/bbb_stream.lzt`, or `make bbb-bbb_stream`.
#include "bbb.h"
#include "mem_be.h"
#include "pjit.h"
#include <stdint.h>

extern void emit_opcode_table(void);

static const uint16_t kernel[] = {0x22D8, 0x5380, 0x66FA, 0x4E4F, 0xD298, 0x5380, 0x66FA, 0x4E4F}; // copy at 0, sum at 8
#define BIG (1u << 20)

static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));
static uint8_t code_mem[256] __attribute__((aligned(256)));
static uint8_t stack_mem[256] __attribute__((aligned(16)));
static uint8_t src[BIG] __attribute__((aligned(4096)));
static uint8_t dst[BIG] __attribute__((aligned(4096)));

static uint32_t run(uint32_t entry, uint32_t a0, uint32_t a1, uint32_t longs) {
    for (int i = 0; i < 8; i++) {
        pjit_set_dn(i, 0);
        pjit_set_an(i, 0);
    }
    pjit_set_dn(0, longs);
    pjit_set_an(0, a0);
    pjit_set_an(1, a1);
    uint32_t sp = (uint32_t)stack_mem + sizeof(stack_mem) - 16;
    pjit_set_an(7, sp);
    cpu->ssp = cpu->usp = BE32(sp);
    pjit_set_sr(0x2700);
    uint32_t t0 = bbb_pmu_cycles();
    pjit_run((uint16_t *)(code_mem + entry));
    return bbb_pmu_cycles() - t0;
}

int main(void) {
    static const uint32_t sizes[] = {BIG, 64 * 1024};
    int ok = 1;

    printf("=== PJIT loops that walk memory (PMU cycles) ===\n");
    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
    cpu->trap_exit_mask = 0x8000;
    emit_opcode_table();
    for (unsigned i = 0; i < sizeof kernel / 2; i++) {
        code_mem[2 * i] = kernel[i] >> 8;
        code_mem[2 * i + 1] = kernel[i];
    }
    for (uint32_t i = 0; i < BIG; i++) src[i] = (uint8_t)(i * 7 + (i >> 9));
    pjit_cache_flush();
    for (unsigned k = 0; k < 2; k++) {
        uint32_t n = sizes[k], longs = n / 4, want = 0;
        for (uint32_t i = 0; i < n; i += 4) want += (uint32_t)src[i] << 24 | src[i + 1] << 16 | src[i + 2] << 8 | src[i + 3];
        run(0, (uint32_t)src, (uint32_t)dst, longs); // translate and warm
        for (uint32_t i = 0; i < n; i++) dst[i] = 0;
        uint32_t c = run(0, (uint32_t)src, (uint32_t)dst, longs);
        for (uint32_t i = 0; i < n; i++)
            if (dst[i] != src[i]) {
                printf("[ERR] copy: byte %u differs\n", (unsigned)i);
                ok = 0;
                break;
            }
        run(8, (uint32_t)src, 0, longs);
        uint32_t s = run(8, (uint32_t)src, 0, longs), got = pjit_get_dn(1);
        if (got != want) {
            printf("[ERR] sum %08X, want %08X\n", (unsigned)got, (unsigned)want);
            ok = 0;
        }
        uint32_t lines = n / 64;
        printf("[%4u KB] copy %u.%02u cycles per 64-byte line, sum %u.%02u\n", (unsigned)(n >> 10), (unsigned)(c / lines), (unsigned)(c % lines * 100 / lines),
            (unsigned)(s / lines), (unsigned)(s % lines * 100 / lines));
    }
    printf("%s\n", ok ? "PASS" : "FAIL");
    return 0;
}
