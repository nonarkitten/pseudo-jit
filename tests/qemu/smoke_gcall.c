/// @file smoke_gcall.c
/// @brief Guarded call stubs (pjit/blk.s, pjit_blk_gptr / pjit_blk_gvec): a block's dynamic JSR or JMP is linked to the block of the target it first had,
/// behind a guard
///        that checks the target again on every execution. Checked, in a loop that runs long enough to be promoted to blocks: a library call through a jump
///        table of JMP abs.L vectors (the guard reads the vector), a vector rewritten after the call site was linked (SetFunction: the new routine must run),
///        one call site that sees two library bases in turn, a callee that tests condition codes set before the JSR (the guard must not change them), a call
///        through a function pointer that is changed between runs, and a JMP (An). Three runs on the same cache: as written, with the vector and the pointer
///        changed, and back. The jump tables are in memory of their own, as a library's are (MakeLibrary builds them in front of the library base): a vector in
///        a 128-byte line the slot cache translated with the code around it would be translated code, and a write to it from outside the guest would not be
///        seen.
#include "blk.h"
#include "mem_be.h"
#include "pjit.h"
#include <stdint.h>

extern void emit_opcode_table(void);

/* m68k-elf-as -m68000; A6 = lib1, A3 = lib1, A2 = lib2 (set before the run):
 start: lea fptr(pc),a4                                                           f_add1: addq.l #1,d0 ; rts           f_d4a: addq.l #1,d4 ; rts
        moveq #0,d0 ; moveq #0,d3 ; moveq #0,d4 ; moveq #0,d5 ; moveq #0,d6        f_add5: addq.l #5,d0 ; rts           f_d4b: add.l #1000,d4 ; rts
        move.l #300,d2                                                            f_flag: beq.s 1f ; add.l #100,d3     f_d5:  addq.l #1,d5 ; rts
 loop:  jsr -6(a6)                 (the vector call)                                      rts                          f_d5b: addq.l #7,d5 ; rts
        moveq #0,d1 ; jsr -12(a6)  (Z set before the call: f_flag adds 1)         1:      addq.l #1,d3 ; rts
        moveq #1,d1 ; jsr -12(a6)  (Z clear: f_flag adds 100)                     fptr:   dc.l <filled in>
        jsr -18(a3) ; exg a3,a2    (one site, lib1 and lib2 in turn)
        movea.l (a4),a1 ; jsr (a1) (a function pointer)
        lea 9f(pc),a1 ; jmp (a1) ; add.l #99,d6
 9:     addq.l #1,d6 ; subq.l #1,d2 ; bne.s loop ; trap #15 */
static const uint16_t prog[] = {
    0x49FA,
    0x0042,
    0x7000,
    0x7600,
    0x7800,
    0x7A00,
    0x7C00,
    0x243C,
    0x0000,
    0x012C,
    0x4EAE,
    0xFFFA,
    0x7200,
    0x4EAE,
    0xFFF4,
    0x7201,
    0x4EAE,
    0xFFF4,
    0x4EAB,
    0xFFEE,
    0xC74A,
    0x2254,
    0x4E91,
    0x43FA,
    0x000A,
    0x4ED1,
    0x0686,
    0x0000,
    0x0063,
    0x5286,
    0x5382,
    0x66D4,
    0x4E4F,
    0x0000,
    0x0000,
    0x0000,
    0x5280,
    0x4E75,
    0x5A80,
    0x4E75,
    0x6708,
    0x0683,
    0x0000,
    0x0064,
    0x4E75,
    0x5283,
    0x4E75,
    0x5284,
    0x4E75,
    0x0684,
    0x0000,
    0x03E8,
    0x4E75,
    0x5285,
    0x4E75,
    0x5E85,
    0x4E75,
};
enum { FPTR = 0x044, F_ADD1 = 0x048, F_ADD5 = 0x04C, F_FLAG = 0x050, F_D4A = 0x05E, F_D4B = 0x062, F_D5 = 0x06A, F_D5B = 0x06E };
enum { LIB1 = 0x40, LIB2 = 0xC0 }; // the library bases in jt[]: each has three vectors in front, at -6, -12 and -18

static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));
static uint8_t code[256] __attribute__((aligned(256)));
static uint8_t jt[256] __attribute__((aligned(256)));
static uint8_t stk[1024] __attribute__((aligned(16)));
static int pass, fail;

static void w32(uint8_t *p, uint32_t v) {
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}
static void vec(uint32_t lib, int lvo, uint32_t target) {
    uint8_t *p = jt + lib - lvo;
    p[0] = 0x4E;
    p[1] = 0xF9;
    w32(p + 2, target);
}
static void check(const char *what, uint32_t got, uint32_t want) {
    if (got == want) pass++;
    else {
        printf("[FAIL] %-52s got %u want %u\n", what, got, want);
        fail++;
    }
}

int main(void) {
    static const struct {
        uint32_t add, fptr, d0, d5;
        const char *name;
    } run[] = {
        {F_ADD1, F_D5, 300, 300, "as written"},
        {F_ADD5, F_D5B, 1500, 2100, "vector and pointer changed"},
        {F_ADD1, F_D5, 300, 300, "and back"},
    };
    printf("=== PJIT smoke test: guarded call stubs ===\n");
    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
    cpu->trap_exit_mask = 0x8000;
    emit_opcode_table();
    for (unsigned i = 0; i < sizeof prog / 2; i++) {
        code[2 * i] = prog[i] >> 8;
        code[2 * i + 1] = (uint8_t)prog[i];
    }
    uint32_t base = (uint32_t)code;
    vec(LIB1, 12, base + F_FLAG);
    vec(LIB1, 18, base + F_D4A);
    vec(LIB2, 6, base + F_ADD1);
    vec(LIB2, 12, base + F_FLAG);
    vec(LIB2, 18, base + F_D4B);
    pjit_cache_flush();
    for (unsigned r = 0; r < 3; r++) {
        vec(LIB1, 6, base + run[r].add); // (a SetFunction from outside: the vector is data, nothing is flushed)
        w32(code + FPTR, base + run[r].fptr);
        for (int i = 0; i < 8; i++) {
            pjit_set_dn(i, 0);
            pjit_set_an(i, 0);
        }
        pjit_set_an(6, (uint32_t)jt + LIB1);
        pjit_set_an(3, (uint32_t)jt + LIB1);
        pjit_set_an(2, (uint32_t)jt + LIB2);
        pjit_set_an(7, (uint32_t)stk + 960);
        cpu->ssp = cpu->usp = BE32((uint32_t)stk + 960);
        pjit_set_sr(0x2700);
        uint32_t routes = pjit_blk.n_route, links = pjit_blk.n_exits;
        pjit_run((uint16_t *)code);
        printf("[RUN %u] %s: %u entries into the block router, %u links made\n", r, run[r].name, pjit_blk.n_route - routes, pjit_blk.n_exits - links);
        check("the vector call (D0)", pjit_get_dn(0), run[r].d0);
        check("the condition codes across the call (D3)", pjit_get_dn(3), 300 * 101);
        check("one site, two library bases (D4)", pjit_get_dn(4), 150 * 1 + 150 * 1000);
        check("the function pointer (D5)", pjit_get_dn(5), run[r].d5);
        check("the JMP (An) (D6)", pjit_get_dn(6), 300);
        check("the loop ran out (D2)", pjit_get_dn(2), 0);
    }
    printf("[TEST] %d passed, %d failed\n", pass, fail);
    printf(fail ? "FAIL\n" : "PASS\n");
    return fail ? 1 : 0;
}
