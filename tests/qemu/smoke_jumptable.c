/// @file smoke_jumptable.c
/// @brief A library's jump table (`JMP abs.L` vectors) is followed, never translated: the guest calls through the vectors (enough times for the blocks to take
///        over), writes the data beside them, then patches a vector as SetFunction does and calls again; the new target must run at once. This harness has no
///        write detection, so a translated vector would keep calling the old target. The jump table's cache line must stay unclaimed.
#include <stdint.h>
#include "pjit.h"
#include "mem_be.h"

extern void emit_opcode_table(void);

static uint8_t  ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));
static uint8_t  big[0x10000] __attribute__((aligned(0x1000)));
static uint8_t  stk[1024] __attribute__((aligned(16)));
static int pass, fail;
static uint8_t *at(uint32_t off) { return big + off; }
static void w16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = (uint8_t)v; }
static void w32(uint8_t *p, uint32_t v) { w16(p, v >> 16); w16(p + 2, v); }
static uint32_t r32(uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void check(const char *what, uint32_t got, uint32_t want)
{
    if (got == want) pass++;
    else { printf("[FAIL] %-52s got 0x%08X want 0x%08X\n", what, got, want); fail++; }
}
static void run(uint32_t pc)
{
    pjit_set_an(7, (uint32_t)stk + 960);
    cpu->ssp = cpu->usp = __builtin_bswap32((uint32_t)stk + 960);
    pjit_set_sr(0x2700);
    pjit_run((uint16_t *)pc);
}

int main(void)
{
    printf("=== PJIT smoke test: jump tables are followed, not translated ===\n");
    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
    emit_opcode_table();
    uint32_t JT = (uint32_t)at(0x4000), F1 = (uint32_t)at(0x1000), F2 = (uint32_t)at(0x1100), F3 = (uint32_t)at(0x1200);
    uint32_t M = (uint32_t)at(0x2000), P = (uint32_t)at(0x3000);
    w16(at(0x4000), 0x4EF9); w32(at(0x4002), F1);             // JT+0: JMP F1
    w16(at(0x4006), 0x4EF9); w32(at(0x4008), F2);             // JT+6: JMP F2
    w32(at(0x400C), 0);                                       // JT+12: the library's data
    w16(at(0x1000), 0x5281); w16(at(0x1002), 0x4E75);         // F1: ADDQ.L #1,D1 ; RTS
    w16(at(0x1100), 0x5282); w16(at(0x1102), 0x4E75);         // F2: ADDQ.L #1,D2 ; RTS
    w16(at(0x1200), 0x5283); w16(at(0x1202), 0x4E75);         // F3: ADDQ.L #1,D3 ; RTS
    uint8_t *p = (uint8_t *)M;                                // M: MOVEA.L #JT,A6 ; MOVE.W #99,D7 ; loop: JSR 0(A6) ; JSR 6(A6) ; MOVE.L D1,12(A6) ; DBF D7,loop ; TRAP #15
    w16(p, 0x2C7C); w32(p + 2, JT); p += 6;
    w16(p, 0x3E3C); w16(p + 2, 99); p += 4;
    uint8_t *loop = p;
    w16(p, 0x4EAE); w16(p + 2, 0); p += 4;
    w16(p, 0x4EAE); w16(p + 2, 6); p += 4;
    w16(p, 0x2D41); w16(p + 2, 12); p += 4;
    w16(p, 0x51CF); w16(p + 2, (uint16_t)(loop - (p + 2))); p += 4;
    w16(p, 0x4E4F);
    p = (uint8_t *)P;                                         // P: MOVEA.L #JT,A6 ; MOVE.W #F3>>16,2(A6) ; MOVE.W #F3,4(A6) ; TRAP #15   (SetFunction of the first vector,
    w16(p, 0x2C7C); w32(p + 2, JT); p += 6;                   //    by words: QEMU, with the MMU off, faults on a long at an address that is only even)
    w16(p, 0x3D7C); w16(p + 2, F3 >> 16); w16(p + 4, 2); p += 6;
    w16(p, 0x3D7C); w16(p + 2, (uint16_t)F3); w16(p + 4, 4); p += 6;
    w16(p, 0x4E4F);

    for (int i = 0; i < 8; i++) { pjit_set_dn(i, 0); pjit_set_an(i, 0); }
    pjit_cache_flush();
    run(M);
    check("100 calls through the first vector (D1)", pjit_get_dn(1), 100);
    check("100 calls through the second vector (D2)", pjit_get_dn(2), 100);
    check("the data beside the vectors (JT+12)", r32(at(0x400C)), 100);
    run(M);
    check("warm: 200 calls through the first vector (D1)", pjit_get_dn(1), 200);
    run(P);
    check("the patched vector (JT+2)", r32(at(0x4002)), F3);
    run(M);
    check("after the patch the first vector calls F3 (D3)", pjit_get_dn(3), 100);
    check("... and F1 no more (D1)", pjit_get_dn(1), 200);
    check("the second vector still calls F2 (D2)", pjit_get_dn(2), 300);
    uint32_t line = (JT & ((1u << DR_TAG_SHIFT) - 1)) >> (DR_TAG_SHIFT - DR_LINE_BITS), tag = JT >> DR_TAG_SHIFT;
    check("the jump table's line was never claimed", cpu->tags[line] == tag, 0);
    printf("[TEST] %d passed, %d failed\n", pass, fail);
    printf(fail ? "FAIL\n" : "PASS\n");
    return fail ? 1 : 0;
}
