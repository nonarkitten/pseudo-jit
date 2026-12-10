/// @file bbb_libcall.c
/// @brief Library calls the way AmigaOS makes them: `JSR -6(A6)` / `JSR -12(A6)` into a jump table of 6-byte entries, each a JMP to a one-instruction routine
/// that
///        returns with RTS. Two loops: every call site always sees the same base ("mono", the common case), and every call site sees the other base each time
///        ("poly": three EXG A5,A6 an iteration, so each site alternates between the libraries: the worst case for anything that remembers one target per
///        site). Timed cached with the ARM cycle counter, cycles per iteration (four calls) from the difference of two loop counts; each loop's D0 at the end
///        is checked against the interpreter's. `make ONBUFFEE=1 ... build/<variant>/buffee/bbb_libcall.lzt`, or `make bbb-bbb_libcall`.
#include "bbb.h"
#include "mem_be.h"
#include "pjit.h"
#include <stdint.h>

extern void emit_opcode_table(void);

#define N_A 20000u
#define N_B 60000u

/* m68k-elf-as -m68000; each loop's count is the long at its word 1 (mono at $00, poly at $28):
 mono:  move.l #N,d2          poly:  move.l #N,d2                  jmp f2(pc) ; nop        f1: addq.l #1,d0 ; rts
        lea lib1(pc),a6              lea lib1(pc),a6               jmp f1(pc) ; nop        f2: add.l d1,d0 ; rts
        lea lib2(pc),a5              lea lib2(pc),a5        lib1:  dc.w 0                  g1: subq.l #2,d0 ; rts
        moveq #0,d0                  moveq #0,d0                   jmp g2(pc) ; nop        g2: eor.l d1,d0 ; rts
        moveq #3,d1                  moveq #3,d1                   jmp g1(pc) ; nop
 1:     jsr -6(a6)            2:     jsr -6(a6) ; exg a5,a6 lib2:  dc.w 0
        jsr -12(a6)                  jsr -6(a6) ; exg a5,a6
        jsr -6(a6)                   jsr -12(a6) ; exg a5,a6
        jsr -12(a6)                  jsr -12(a6)
        subq.l #1,d2                 subq.l #1,d2
        bne.s 1b                     bne.s 2b
        trap #15                     trap #15 */
static const uint16_t kernel[] = {
    0x243C,
    0x0000,
    0x03E8,
    0x4DFA,
    0x005A,
    0x4BFA,
    0x0064,
    0x7000,
    0x7203,
    0x4EAE,
    0xFFFA,
    0x4EAE,
    0xFFF4,
    0x4EAE,
    0xFFFA,
    0x4EAE,
    0xFFF4,
    0x5382,
    0x66EC,
    0x4E4F,
    0x243C,
    0x0000,
    0x03E8,
    0x4DFA,
    0x0032,
    0x4BFA,
    0x003C,
    0x7000,
    0x7203,
    0x4EAE,
    0xFFFA,
    0xCB4E,
    0x4EAE,
    0xFFFA,
    0xCB4E,
    0x4EAE,
    0xFFF4,
    0xCB4E,
    0x4EAE,
    0xFFF4,
    0x5382,
    0x66E6,
    0x4E4F,
    0x4EFA,
    0x001E,
    0x4E71,
    0x4EFA,
    0x0014,
    0x4E71,
    0x0000,
    0x4EFA,
    0x0018,
    0x4E71,
    0x4EFA,
    0x000E,
    0x4E71,
    0x0000,
    0x5280,
    0x4E75,
    0xD081,
    0x4E75,
    0x5580,
    0x4E75,
    0xB380,
    0x4E75,
};

static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));
static uint8_t code_mem[256] __attribute__((aligned(256)));
static uint8_t stack_mem[256] __attribute__((aligned(16)));

static void load(uint32_t entry, uint32_t n) {
    for (unsigned i = 0; i < sizeof kernel / 2; i++) {
        code_mem[2 * i] = kernel[i] >> 8;
        code_mem[2 * i + 1] = kernel[i];
    }
    code_mem[entry + 2] = n >> 24;
    code_mem[entry + 3] = n >> 16;
    code_mem[entry + 4] = n >> 8;
    code_mem[entry + 5] = n;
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

static uint32_t timed(uint32_t entry, uint32_t n, uint32_t *d0) {
    load(entry, n);
    uint32_t t0 = bbb_pmu_cycles();
    pjit_run((uint16_t *)(code_mem + entry));
    uint32_t t1 = bbb_pmu_cycles();
    *d0 = pjit_get_dn(0);
    if (pjit_get_dn(2) != 0) printf("[ERR] D2 = %u at exit\n", pjit_get_dn(2));
    return t1 - t0;
}

int main(void) {
    static const struct {
        const char *name;
        uint32_t entry;
    } loop[] = {{"mono", 0x00}, {"poly", 0x28}};
    int ok = 1;

    printf("=== PJIT library calls on the BeagleBone (PMU cycles) ===\n");
    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
    cpu->trap_exit_mask = 0x8000;
    emit_opcode_table();
    for (unsigned k = 0; k < 2; k++) {
        uint32_t i_a, i_b, a0, b0;
        pjit_translate_from(0xFFFFFFFFu);
        timed(loop[k].entry, N_A, &i_a); // the interpreter's D0 is the reference
        timed(loop[k].entry, N_B, &i_b);
        pjit_translate_from(XLAT_FROM_DEFAULT);
        uint32_t a = timed(loop[k].entry, N_A, &a0), b = timed(loop[k].entry, N_B, &b0);
        uint32_t per_x100 = (uint32_t)(((uint64_t)(b - a) * 100) / (N_B - N_A));
        printf("[%s] %u -> %u cycles for %u -> %u iterations: %u.%02u cycles per iteration (4 calls, 4 jumps, 4 returns)\n", loop[k].name, a, b, N_A, N_B,
            per_x100 / 100, per_x100 % 100);
        printf("[%s] D0 %08X / %08X at exit (interpreted: %08X / %08X)\n", loop[k].name, a0, b0, i_a, i_b);
        ok &= a0 == i_a && b0 == i_b;
    }
    printf("%s\n", ok ? "PASS" : "FAIL (D0 at exit)");
    return 0;
}
