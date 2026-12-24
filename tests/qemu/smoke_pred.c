/// @file smoke_pred.c
/// @brief Predicated short branches in blocks (pjit/blk.s, p1_pred / blk_pred): a forward Bcc over one or two plain instructions becomes those instructions under
///        the inverse condition. A loop that runs long enough to be promoted to a block, with the data changing every iteration so that each branch is taken some
///        times and not others: Bcc over MOVEQ, MOVE.L, ADDQ, a CLR.W + BSET pair, a store, a MOVE.W load with an ADDA (two instructions), with the condition codes
///        after the join read by Scc and the X flag of a skipped ADDQ read by ADDX. The registers, SR and the store are compared with the interpreter's; how many
///        branches were turned into conditional instructions is printed (and must not be 0). A second program skips the second of two compares (a 64-bit compare, as
///        timer.device sorts its requests): the branch after the join reads the carry of whichever ran last.
#include <stdint.h>
#include "pjit.h"
#include "mem_be.h"
#include "blk.h"

extern void emit_opcode_table(void);

/* m68k-elf-as -m68000; A0 = a long of scratch memory, A1 = 0 (set before the run):
 start: move.l #1000,d7 ; moveq #0,d1-d6
 loop:  move.l d7,d0 ; and.l #3,d0
        tst.l d0 ; beq.s 1f ; moveq #5,d1         1: add.l d1,d2
        cmp.l #2,d0 ; bne.s 2f ; move.l d7,d3     2: add.l d3,d4
        cmp.l #1,d0 ; bge.s 3f ; addq.l #7,d5
 3:     btst #0,d7 ; beq.s 4f ; clr.w d6 ; bset #3,d6
 4:     tst.l d4 ; bmi.s 5f ; move.l d4,(a0)
 5:     tst.l d0 ; beq.s 6f ; moveq #-1,d1        6: smi d6                    (N after the join: the TST's or the MOVEQ's)
        cmp.l #3,d0 ; bcs.s 7f ; addq.l #1,d5     7: addx.l d0,d5              (X: the CMP's or the ADDQ's)
        cmp.w d0,d7 ; bgt.s 8f ; move.w (a0),d3 ; add.l d0,a1
 8:     move.l a1,d0 ; add.l d0,d4 ; subq.l #1,d7 ; bne loop ; trap #15 */
static const uint16_t prog[] = {
    0x2E3C, 0x0000, 0x03E8, 0x7200, 0x7400, 0x7600, 0x7800, 0x7A00, 0x7C00, 0x2007, 0x0280, 0x0000, 0x0003, 0x4A80, 0x6702, 0x7205,
    0xD481, 0x0C80, 0x0000, 0x0002, 0x6602, 0x2607, 0xD883, 0x0C80, 0x0000, 0x0001, 0x6C02, 0x5E85, 0x0807, 0x0000, 0x6706, 0x4246,
    0x08C6, 0x0003, 0x4A84, 0x6B02, 0x2084, 0x4A80, 0x6702, 0x72FF, 0x5BC6, 0x0C80, 0x0000, 0x0003, 0x6502, 0x5285, 0xDB80, 0xBE40,
    0x6E04, 0x3610, 0xD3C0, 0x2009, 0xD880, 0x5387, 0x6600, 0xFFA4, 0x4E4F,
};

/* start: move.l #1000,d7 ; moveq #0,d1-d3
 loop:  move.l d7,d0 ; and.l #1,d0
        cmp.l #1,d0 ; bne.s 1f ; move.l d7,d1 ; cmp.l #500,d1
 1:     bcs.s 2f ; addq.l #1,d2 ; add.l d2,d3 ; neg.l d3               (C: the first compare's when the second is skipped)
 2:     subq.l #1,d7 ; bne loop ; trap #15 */
static const uint16_t prog2[] = {
    0x2E3C, 0x0000, 0x03E8, 0x7200, 0x7400, 0x7600, 0x2007, 0x0280, 0x0000, 0x0001, 0x0C80, 0x0000, 0x0001, 0x6608, 0x2207, 0x0C81,
    0x0000, 0x01F4, 0x6506, 0x5282, 0xD682, 0x4483, 0x5387, 0x6600, 0xFFDC, 0x4E4F,
};

/* start: move.l #1000,d7 ; moveq #0,d1-d6
 loop:  move.l d7,d0 ; and.l #3,d0
        bsr.s sub ; bcs.s 1f ; addq.l #1,d2 ; add.l d2,d3 ; neg.l d3    (C: the answer of a routine that ends behind its compare's branch)
 1:     cmp.l #2,d0 ; bne.s 3f ; add.l d0,d4 ; add.l d0,d4 ; add.l d0,d4
 3:     move.l d7,a1 ; bcs.s 4f ; addq.l #1,d5 ; add.l d5,d6 ; neg.l d6 (C: the compare's or the ADD's, past a MOVEA, which leaves it)
 4:     subq.l #1,d7 ; bne loop ; trap #15
 sub:   cmp.l #1,d0 ; bne.s 5f ; add.l d0,d1 ; add.l d0,d1 ; add.l d0,d1
 5:     rts */
static const uint16_t prog3[] = {
    0x2E3C, 0x0000, 0x03E8, 0x7200, 0x7400, 0x7600, 0x7800, 0x7A00, 0x7C00, 0x2007, 0x0280, 0x0000, 0x0003, 0x6128, 0x6506, 0x5282,
    0xD682, 0x4483, 0x0C80, 0x0000, 0x0002, 0x6606, 0xD880, 0xD880, 0xD880, 0x2247, 0x6506, 0x5285, 0xDC85, 0x4486, 0x5387, 0x6600,
    0xFFD2, 0x4E4F, 0x0C80, 0x0000, 0x0001, 0x6606, 0xD280, 0xD280, 0xD280, 0x4E75,
};

static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));
static uint8_t code[256] __attribute__((aligned(256)));
static uint8_t scratch[16] __attribute__((aligned(16)));
static uint8_t stk[1024] __attribute__((aligned(16)));
static int pass, fail;

struct state { uint32_t d[8], a[7], sr, mem; };

static void run(struct state *s)
{
    for (int i = 0; i < 16; i++) scratch[i] = 0;
    for (int i = 0; i < 8; i++) { pjit_set_dn(i, 0); pjit_set_an(i, 0); }
    pjit_set_an(0, (uint32_t)scratch);
    pjit_set_an(7, (uint32_t)stk + 960);
    cpu->ssp = cpu->usp = __builtin_bswap32((uint32_t)stk + 960);
    pjit_set_sr(0x2700);
    pjit_run((uint16_t *)code);
    for (int i = 0; i < 8; i++) s->d[i] = pjit_get_dn(i);
    for (int i = 0; i < 7; i++) s->a[i] = pjit_get_an(i);
    s->sr = pjit_get_sr();
    s->mem = (uint32_t)scratch[0] << 24 | scratch[1] << 16 | scratch[2] << 8 | scratch[3];
}

static void check(const char *what, uint32_t got, uint32_t want)
{
    if (got == want) pass++;
    else { printf("[FAIL] %-10s got %08X want %08X\n", what, got, want); fail++; }
}

/// Runs p under the interpreter (the reference), then translated, promoted, and from the blocks as they are. all: a branch must have been predicated.
static void test(const uint16_t *p, unsigned words, int all)
{
    struct state ref, got;
    static const char *dn[] = { "D0", "D1", "D2", "D3", "D4", "D5", "D6", "D7" }, *an[] = { "A0", "A1", "A2", "A3", "A4", "A5", "A6" };

    for (unsigned i = 0; i < words; i++) { code[2 * i] = p[i] >> 8; code[2 * i + 1] = (uint8_t)p[i]; }
    pjit_translate_from(0xFFFFFFFFu);
    pjit_cache_flush();
    run(&ref);                                              // the interpreter: the reference
    pjit_translate_from(XLAT_FROM_DEFAULT);
    pjit_cache_flush();
    uint32_t n0 = pjit_blk.n_pred, no0 = pjit_blk.n_pred_no;
    for (int r = 0; r < 3; r++) {                           // translated, then promoted, then from the blocks as they are
        run(&got);
        for (int i = 0; i < 8; i++) check(dn[i], got.d[i], ref.d[i]);
        for (int i = 0; i < 7; i++) check(an[i], got.a[i], ref.a[i]);
        check("SR", got.sr, ref.sr);
        check("(A0)", got.mem, ref.mem);
    }
    printf("[PRED] %u branches turned into conditional instructions, %u left as branches (their ARM words did not allow it)\n",
           pjit_blk.n_pred - n0, pjit_blk.n_pred_no - no0);
#if !defined(BLK_RING_KB) || BLK_RING_KB >= 64
    if (all) check("predicated", pjit_blk.n_pred - n0 > 0, 1);    // (a small ring caps blocks below the size of this loop: then nothing is there to predicate)
#endif
}

int main(void)
{
    printf("=== PJIT smoke test: predicated short branches ===\n");
    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
    cpu->trap_exit_mask = 0x8000;
    emit_opcode_table();
    test(prog, sizeof prog / 2, 1);
    test(prog2, sizeof prog2 / 2, 0);
    test(prog3, sizeof prog3 / 2, 0);
    printf("[TEST] %d passed, %d failed\n", pass, fail);
    printf(fail ? "FAIL\n" : "PASS\n");
    return fail ? 1 : 0;
}
