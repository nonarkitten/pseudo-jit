/// @file smoke_midword.c
/// @brief A branch into the middle of an instruction: the skip a compiler makes of a compare with an immediate, whose second word is the instruction the branch
///        wants (`beq.s X ; dc.w $0C40 ; X: moveq #-1,d0`: falling through runs CMPI.W #$70FF,D0, the branch runs the MOVEQ). Kickstart 3.2's graphics.library
///        ends its display mode walk this way. The words are entered both ways in turn, twenty times, at each position in a cache line's 16-byte groups.
#include "cp15.h"
#include "mem_be.h"
#include "pjit.h"
#include "pjit_libc.h"
#include <stdint.h>

extern void qemu_exit(void);
extern void emit_opcode_table(void);

static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));
static uint8_t low_mem[1024 * 1024] __attribute__((aligned(1024 * 1024)));
static uint32_t mmu_pagetable[4096] __attribute__((aligned(16384)));
static void map_low(void) {
    for (uint32_t i = 0; i < 4096; i++) mmu_pagetable[i] = ((i << 20) & 0xFFF00000u) | 0xC0Eu;
    mmu_pagetable[0] = ((uint32_t)low_mem & 0xFFF00000u) | 0xC0Eu;
    CP15TtbCtlTtb0Config();
    CP15Ttb0Set((uint32_t)mmu_pagetable);
    CP15DomainAccessClientSet();
    CP15TlbInvalidate();
    CP15MMUEnable();
}

static uint32_t at;
static void w(uint16_t v) {
    write_BE_word((uint32_t)low_mem + at, v);
    at += 2;
}

/// The program at $1000 + 2 * nops: D3 sums D0 over 20 passes, 5 where the compare ran (it changes only the flags), the skipped-to words' value where they did.
static void load(uint32_t nops, const uint16_t *skip, uint32_t n) {
    memset(low_mem + 0x1000, 0, 0x100);
    at = 0x1000;
    while (nops--) w(0x4E71);
    w(0x7413); // moveq #19,d2
    w(0x7600); // moveq #0,d3
    uint32_t top = at;
    w(0x7005); // L: moveq #5,d0
    w(0x0802);
    w(0x0000); //    btst #0,d2
    w(0x6702); //    beq.s X
    for (uint32_t i = 0; i < n; i++) w(skip[i]); // the compare's opcode ; X: its immediate, one or two instructions
    w(0xD680);                                   //    add.l d0,d3
    w(0x51CA);
    w((uint16_t)(top - at)); // dbf d2,L
    w(0x23C3);
    w(0x0001);
    w(0x0000); //    move.l d3,$10000
    w(0x4E75);
    at = 0x100;
    w(0x4E4F);                                         // TRAP #15
    write_BE_long((uint32_t)low_mem + 0xF7FFC, 0x100); // the return address
    write_BE_long((uint32_t)low_mem + 0x10000, 0);
}

static uint32_t run(uint32_t threshold) {
    pjit_translate_from(threshold);
    for (int i = 0; i < 8; i++) {
        pjit_set_dn(i, 0);
        pjit_set_an(i, 0);
    }
    pjit_set_an(7, 0xF7FFC);
    pjit_set_sr(0x2700);
    pjit_run((uint16_t *)0x1000);
    return read_BE_long((uint32_t)low_mem + 0x10000);
}

int main(void) {
    static const struct {
        const char *name;
        uint16_t n, words[3];
        uint32_t want;
    } forms[] = {
        {"cmpi.w #,d0 / moveq #-1,d0", 2, {0x0C40, 0x70FF}, 40},
        {"cmp.w #,d0 / moveq #1,d0", 2, {0xB07C, 0x7001}, 60},
        {"cmpi.w #,d1 / clr.l d0", 2, {0x0C41, 0x4280}, 50},
        {"cmpi.l #,d0 / moveq #1,d0 ; addq.l #1,d0", 3, {0x0C80, 0x7001, 0x5280}, 70},
        {"cmp.l #,d0 / moveq #2,d0 ; addq.l #1,d0", 3, {0xB0BC, 0x7002, 0x5280}, 80},
    };
    int failures = 0;
    printf("=== PJIT smoke test: a branch into the middle of an instruction ===\n");
    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
    emit_opcode_table();
    map_low();
    for (unsigned f = 0; f < sizeof forms / sizeof *forms; f++)
        for (int mode = 0; mode < 2; mode++) {
            int bad = 0;
            uint32_t last = 0;
            for (uint32_t nops = 0; nops < 16; nops++) {
                pjit_cache_flush();
                load(nops, forms[f].words, forms[f].n);
                uint32_t r = run(mode ? 0u : 0xFFFFFFFFu);
                if (r != forms[f].want) bad++, last = r;
            }
            printf("[TEST] %s, %s: ", forms[f].name, mode ? "cached" : "interpreted");
            if (bad)
                printf("%d of 16 positions wrong, the last %u (want %u) FAIL\n", bad, (unsigned)last, (unsigned)forms[f].want);
            else
                printf("ok\n");
            failures += bad;
        }
    printf(failures ? "FAIL\n" : "PASS\n");
    qemu_exit();
    return failures;
}
