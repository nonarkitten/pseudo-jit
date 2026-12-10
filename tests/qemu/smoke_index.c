/// @file smoke_index.c
/// @brief Every (d8,An,Xn) / (d8,PC,Xn) index register and size, as a source (LEA, and for (d8,PC,Xn) loads, BTST #n, whose address is in r2, MOVEM
///        and the jump tables' JMP and JSR) and as a destination (MOVE.L Dn,<ea>): D0-D7 and A0-A7, .W (sign-extended) and .L, positive and negative d8. In the
///        DR cache these are built into the slots by pjit_fill, so this exercises that code for all 32 index forms; with 2-word slots none of them may be left
///        to the interpreter.
#include "cp15.h"
#include "mem_be.h"
#include "pjit.h"
#include <stdint.h>

extern void emit_opcode_table(void);

static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));
static uint16_t prog[16] __attribute__((aligned(256)));
static uint32_t mmu_pagetable[4096] __attribute__((aligned(16384)));
static uint8_t area[0x20000] __attribute__((aligned(16)));
static uint8_t stk[256] __attribute__((aligned(16)));
static int pass, fail;
static void wbe(uint16_t *a, uint16_t v) {
    ((uint8_t *)a)[0] = v >> 8;
    ((uint8_t *)a)[1] = (uint8_t)v;
}
static void check(const char *what, uint32_t got, uint32_t want, uint32_t ctx) {
    if (got == want) pass++;
    else {
        if (fail < 20) printf("[FAIL] %s (ext %04X): got 0x%08X want 0x%08X\n", what, ctx, got, want);
        fail++;
    }
}

int main(void) {
    // unaligned long stores: QEMU only allows them with the MMU on
    for (uint32_t i = 0; i < 4096; i++) mmu_pagetable[i] = ((i << 20) & 0xFFF00000u) | 0xC0Eu;
    CP15TtbCtlTtb0Config();
    CP15Ttb0Set((uint32_t)mmu_pagetable);
    CP15DomainAccessClientSet();
    CP15TlbInvalidate();
    CP15MMUEnable();
    printf("=== PJIT smoke test: every index register in (d8,An,Xn) and (d8,PC,Xn) ===\n");
    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
#ifndef PJIT_TEST_DR
    pjit_translate_from(0xFFFFFFFFu);
#endif
    emit_opcode_table();
    const uint32_t X = 0x0000F678; // the low word is negative: .W and .L differ
    const uint32_t base = (uint32_t)area + 0x10000;
    // 0: LEA (d8,A0,Xn),A1   1: LEA (d8,PC,Xn),A1   2: MOVE.L D2,(d8,A0,Xn)   3: MOVE.L (d8,PC,Xn),D3   4: BTST #5,(d8,PC,Xn)
    // 5: MOVE.L (d8,PC,Xn),(16,A0) (three words: the destination's prefix after the source's, then the call to the DT entry)
    // 6: JMP (d8,PC,Xn)   7: JSR (d8,PC,Xn): the index register is set so that the target is the MOVEQ #1,D7 behind the fall-through's MOVEQ #2,D7
    // 8: MOVEM.L (d8,PC,Xn),D3/D4 (the register mask comes before the extension word)
    for (int form = 0; form < 9; form++)
        for (int reg = 0; reg < 16; reg++)
            for (int lng = 0; lng < 2; lng++)
                for (int k = 0; k < 2; k++) {
                    if (form == 2 && (reg == 2 || reg == 8 || reg == 15)) continue;                                       // those would be wild store addresses
                    if ((form >= 3 && form < 6 || form == 8) && (reg == 2 || ((reg == 8 || reg == 15) && lng))) continue; // and these wild load addresses
                    if ((form == 6 || form == 7) && reg == 15) continue;                                                  // A7 is the stack JSR pushes to
                    int8_t d8 = k ? -6 : 10;
                    uint16_t ext = (uint16_t)((reg << 12) | (lng << 11) | (uint8_t)d8);
                    static const uint16_t opw[9] = {0x43F0, 0x43FB, 0x2182, 0x263B, 0x083B, 0x217B, 0x4EFB, 0x4EBB, 0x4CFB};
                    int n = 0;
                    wbe(&prog[n++], opw[form]);
                    if (form == 4) wbe(&prog[n++], 5);
                    if (form == 8) wbe(&prog[n++], 0x0018);
                    uint16_t *extw = &prog[n];
                    wbe(&prog[n++], ext);
                    if (form == 5) wbe(&prog[n++], 16);
                    if (form == 6 || form == 7) {
                        wbe(&prog[n++], 0x7E02);
                        wbe(&prog[n++], 0x4E4F);
                        wbe(&prog[n++], 0x7E01);
                    }
                    wbe(&prog[n++], 0x4E4F);
                    write_BE_long(base + 16, 0);
                    for (int i = 0; i < 8; i++) {
                        pjit_set_dn(i, X);
                        pjit_set_an(i, X);
                    }
                    pjit_set_dn(2, 0xCAFEBABE);
                    pjit_set_an(0, base);
                    pjit_set_an(7, (uint32_t)stk + 224);
                    cpu->ssp = cpu->usp = BE32((uint32_t)stk + 224);
                    pjit_set_sr(0x2700);
                    uint32_t regval = reg < 8 ? (reg == 2 ? 0xCAFEBABE : X) : (reg == 8 ? base : reg == 15 ? (uint32_t)stk + 224 : X);
                    if (form == 6 || form == 7) { // the target, &prog[4], is 6 bytes after the extension word
                        int32_t diff = 6 - d8;
                        regval = lng ? (uint32_t)diff : 0xABCD0000u | (uint16_t)diff;
                        pjit_set_dn(7, 0);
                        if (reg < 8) pjit_set_dn(reg, regval);
                        else
                            pjit_set_an(reg - 8, regval);
                    }
                    pjit_cache_flush();
                    pjit_run(prog);
                    uint32_t idx = lng ? regval : (uint32_t)(int32_t)(int16_t)regval;
                    uint32_t basev = form == 0 || form == 2 ? base : (uint32_t)extw;
                    uint32_t want = basev + (uint32_t)(int32_t)d8 + idx;
                    if (form < 2) check(form ? "LEA (d8,PC,Xn)" : "LEA (d8,A0,Xn)", pjit_get_an(1), want, ext);
                    else if (form == 2)
                        check("MOVE.L D2,(d8,A0,Xn)", read_BE_long(want), 0xCAFEBABE, ext);
                    else if (form == 3)
                        check("MOVE.L (d8,PC,Xn),D3", pjit_get_dn(3), read_BE_long(want), ext);
                    else if (form == 4)
                        check("BTST #5,(d8,PC,Xn): Z", pjit_get_sr() & 4, *(uint8_t *)want & 0x20 ? 0 : 4, ext);
                    else if (form == 5)
                        check("MOVE.L (d8,PC,Xn),(16,A0)", read_BE_long(base + 16), read_BE_long(want), ext);
                    else if (form == 6)
                        check("JMP (d8,PC,Xn): the target ran", pjit_get_dn(7), 1, ext);
                    else if (form == 8) {
                        check("MOVEM.L (d8,PC,Xn),D3/D4: D3", pjit_get_dn(3), read_BE_long(want), ext);
                        check("MOVEM.L (d8,PC,Xn),D3/D4: D4", pjit_get_dn(4), read_BE_long(want + 4), ext);
                    } else {
                        check("JSR (d8,PC,Xn): the target ran", pjit_get_dn(7), 1, ext);
                        check("JSR (d8,PC,Xn): the return address", read_BE_long(pjit_get_an(7)), (uint32_t)(extw + 1), ext);
                    }
                }
#if defined(PJIT_TEST_DR)
    printf("[SLOTS] %u instructions placed, %u longer than their span (interpreted, the last %04X)\n", (unsigned)pjit_place.fit, (unsigned)pjit_place.interp,
        (unsigned)pjit_place.op);
    check("instructions longer than their span (interpreted)", pjit_place.interp, 0, 0);
#endif
    printf("[TEST] %d passed, %d failed\n", pass, fail);
    printf(fail ? "FAIL\n" : "PASS\n");
    return fail ? 1 : 0;
}
