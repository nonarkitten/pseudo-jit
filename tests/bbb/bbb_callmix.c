/// @file bbb_callmix.c
/// @brief A loop of calls into short routines, the shape of SysInfo's speed test: six BSRs per iteration into MULS/MULU, DIVU/DIVS, shifts, logic and D0
///        arithmetic (with a nested BSR and a PC-relative load), each ending in RTS. Most of the work is on D0. Timed cached with the ARM cycle counter, cycles
///        per iteration from the difference of two loop counts. `make ONBUFFEE=1 ... build/<variant>/buffee/bbb_callmix.lzt`, or `make bbb-bbb_callmix`.
#include "bbb.h"
#include "mem_be.h"
#include "pjit.h"
#include <stdint.h>

extern void emit_opcode_table(void);

#define N_A 20000u
#define N_B 60000u

/* m68k-elf-as -m68000; the loop count is the long at word 1:
 start:  move.l #N,d2                 fmul:   move.w #1234,d1          fshift: lsl.l #3,d0        farith: add.l d0,d0
 loop:   bsr.s fmul                           move.l #5678,d0                  asr.l #2,d0                addq.l #3,d0
         bsr.s fdiv                           muls.w d1,d0                     rol.l #5,d0                sub.l d1,d0
         bsr.s fshift                         mulu.w d1,d0                     ror.w #1,d0                lea data(pc),a0
         bsr.s flogic                         rts                              rts                        move.l (a0),d0
         bsr.s farith                 fdiv:   move.l #100000,d0        flogic: andi.l #$00FF00FF,d0       add.l 4(a0),d0
         bsr.s farith                         move.w #77,d1                    ori.w #$1234,d0            bsr.s fleaf
         subq.l #1,d2                         divu.w d1,d0                     eori.l #$0F0F0F0F,d0       swap d0
         bne.s loop                           ext.l d0                         not.l d0                   ext.l d0
         trap #15                             divs.w d1,d0                     and.l d1,d0                exg d0,d1
                                              rts                              rts                        neg.l d0
                                                                                                          rts
                                                                                                  fleaf:  rts
                                                                                                  data:   dc.l $13039, 678 */
static const uint16_t kernel[] = {
    0x243C,
    0x0000,
    0x03E8,
    0x6110,
    0x611E,
    0x612E,
    0x6136,
    0x614A,
    0x6148,
    0x5382,
    0x66F0,
    0x4E4F,
    0x323C,
    0x04D2,
    0x203C,
    0x0000,
    0x162E,
    0xC1C1,
    0xC0C1,
    0x4E75,
    0x203C,
    0x0001,
    0x86A0,
    0x323C,
    0x004D,
    0x80C1,
    0x48C0,
    0x81C1,
    0x4E75,
    0xE788,
    0xE480,
    0xEB98,
    0xE258,
    0x4E75,
    0x0280,
    0x00FF,
    0x00FF,
    0x0040,
    0x1234,
    0x0A80,
    0x0F0F,
    0x0F0F,
    0x4680,
    0xC081,
    0x4E75,
    0xD080,
    0x5680,
    0x9081,
    0x41FA,
    0x0016,
    0x2010,
    0xD0A8,
    0x0004,
    0x610A,
    0x4840,
    0x48C0,
    0xC141,
    0x4480,
    0x4E75,
    0x4E75,
    0x0001,
    0x3039,
    0x0000,
    0x02A6,
};

static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));
static uint8_t code_mem[256] __attribute__((aligned(256)));
static uint8_t stack_mem[256] __attribute__((aligned(16)));

static void load(uint32_t n) {
    for (unsigned i = 0; i < sizeof kernel / 2; i++) {
        code_mem[2 * i] = kernel[i] >> 8;
        code_mem[2 * i + 1] = kernel[i];
    }
    code_mem[2] = n >> 24;
    code_mem[3] = n >> 16;
    code_mem[4] = n >> 8;
    code_mem[5] = n;
    for (int i = 0; i < 8; i++) {
        pjit_set_dn(i, 0);
        pjit_set_an(i, 0);
    }
    uint32_t sp = (uint32_t)stack_mem + sizeof(stack_mem) - 16;
    pjit_set_an(7, sp);
    cpu->ssp = cpu->usp = BE32(sp);
    pjit_set_sr(0x2700);
    pjit_cache_flush();
}

static uint32_t timed(uint32_t n, uint32_t *d0, uint32_t *d1) {
    load(n);
    uint32_t t0 = bbb_pmu_cycles();
    pjit_run((uint16_t *)code_mem);
    uint32_t t1 = bbb_pmu_cycles();
    *d0 = pjit_get_dn(0);
    *d1 = pjit_get_dn(1);
    if (pjit_get_dn(2) != 0) printf("[ERR] D2 = %u at exit\n", pjit_get_dn(2));
    return t1 - t0;
}

int main(void) {
    uint32_t i0, i1, a0, a1, b0, b1;

    printf("=== PJIT call mix on the BeagleBone (PMU cycles) ===\n");
    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
    cpu->trap_exit_mask = 0x8000;
    emit_opcode_table();
    pjit_translate_from(0xFFFFFFFFu);
    timed(100, &i0, &i1); // every iteration ends in the same state: the interpreter's is the reference
    pjit_translate_from(XLAT_FROM_DEFAULT);
    uint32_t a = timed(N_A, &a0, &a1), b = timed(N_B, &b0, &b1);
    uint32_t per_x100 = (uint32_t)(((uint64_t)(b - a) * 100) / (N_B - N_A));
    printf("[cached] %u -> %u cycles for %u -> %u iterations: %u.%02u cycles per iteration (56 68K instructions)\n", a, b, N_A, N_B, per_x100 / 100,
        per_x100 % 100);
    printf("[cached] D0 %08X D1 %08X at exit (interpreted: %08X %08X)\n", b0, b1, i0, i1);
    printf("%s\n", i0 == 0xFFFFFFFFu && i1 == 1 && a0 == i0 && b0 == i0 && a1 == i1 && b1 == i1 ? "PASS" : "FAIL (D0 / D1 at exit)");
    return 0;
}
