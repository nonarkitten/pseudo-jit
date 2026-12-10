/// @file buffee_natfeat.c
/// @brief Native Features on the board, with everything the calls touch in chip RAM: the guest's stack, a feature's name, a BUFFEE_CONTROL request block and
/// its
///        reply, NF_NAME's buffer. On a board without the byte swapper the C that serves the calls (pjit/natfeat.c, platform/buffee/control.c) reaches them
///        only through the bus emulation. The request is BFC_STATUS, which reads the flash and the EEPROM and writes nothing. Ends with PASS or FAIL.
#include "bbb.h"
#include "buffee.h"
#include "control.h"
#include "mem_be.h"
#include "natfeat.h"
#include "pjit.h"
#include <stdint.h>

extern void emit_opcode_table(void);
#define GUEST_CODE 0x00201000u /* in the board's DRAM: run with a region there (run_region.py 200000/8) */
#define DRAM_BASE  0x00220000u /* the same in the board's DRAM, for comparison */
#define CHIP_BASE  0x00060000u
/* from the base: the name "BUFFEE_CONTROL" at +0 and "NF_NAME" at +$20, NF_NAME's 32-byte buffer at +$100, the request block at +$200, its 4 KB reply at
   +$1000, the guest's A7 at +$10000 */

static uint32_t hw;
static void w(uint16_t v) {
    write_BE_word(GUEST_CODE + hw * 2, v);
    hw++;
}
static void wl(uint32_t v) {
    w(v >> 16);
    w(v & 0xFFFF);
}
static void put_str(uint32_t a, const char *s) {
    do write_BE_byte(a++, (uint8_t)*s);
    while (*s++);
}

static int bad;
static void check(const char *what, uint32_t got, uint32_t want) {
    printf("[NATFEAT] %-44s %08X %s\n", what, (unsigned)got, got == want ? "ok" : "FAIL");
    bad += got != want;
}

static void run_case(const char *where, uint32_t base) {
    uint32_t name = base, buf = base + 0x100, req = base + 0x200, rep = base + 0x1000, stack = base + 0x10000;

    printf("[NATFEAT] --- %s ---\n", where);
    put_str(name, "BUFFEE_CONTROL");
    put_str(name + 0x20, "NF_NAME");
    for (uint32_t i = 0; i < 64; i += 4) write_BE_long(req + i, 0);
    write_BE_long(req + 0, sizeof(bfc_req_t));
    write_BE_long(req + 4, BFC_STATUS);
    write_BE_long(req + 32, rep);
    write_BE_long(req + 36, 4096);
    write_BE_long(req + 40, 0xDEADBEEF);
    write_BE_long(rep, 0);
    write_BE_long(buf, 0);

    hw = 0;
    w(0x4879);
    wl(name);
    w(0x42A7);
    w(0x7300);
    w(0x508F); /* PEA name ; CLR.L -(A7) ; NF_ID ; ADDQ.L #8,A7 */
    w(0x2E00); /* MOVE.L D0,D7 */
    w(0x4879);
    wl(req);
    w(0x2F07);
    w(0x5297);
    w(0x42A7);
    w(0x7301); /* PEA req ; MOVE.L D7,-(A7) ; ADDQ.L #1,(A7) ; CLR.L -(A7) ; NF_CALL */
    w(0x4FEF);
    w(12);
    w(0x2C00); /* LEA 12(A7),A7 ; MOVE.L D0,D6 */
    w(0x4879);
    wl(name + 0x20);
    w(0x42A7);
    w(0x7300);
    w(0x508F); /* NF_ID("NF_NAME") */
    w(0x4878);
    w(32);
    w(0x4879);
    wl(buf);
    w(0x2F00);
    w(0x5297);
    w(0x42A7);
    w(0x7301); /* PEA 32.W ; PEA buf ; MOVE.L D0,-(A7) ; ADDQ.L #1,(A7) ; CLR.L ; NF_CALL */
    w(0x4FEF);
    w(16);
    w(0x2A00); /* LEA 16(A7),A7 ; MOVE.L D0,D5 */
    w(0x280F); /* MOVE.L A7,D4 (it must be where it started) */
    w(0x4E4F); /* TRAP #15 */

    for (int i = 0; i < 8; i++) {
        pjit_set_dn(i, 0);
        pjit_set_an(i, 0);
    }
    pjit_set_an(7, stack);
    cpu->ssp = cpu->usp = BE32(stack);
    pjit_set_sr(0x2700);
    pjit_cache_flush();
    uint32_t t0 = bbb_pmu_cycles();
    uint32_t v = pjit_run((uint16_t *)GUEST_CODE);
    uint32_t cycles = bbb_pmu_cycles() - t0;

    char reply[24], text[16];
    for (int i = 0; i < 23; i++) reply[i] = (char)read_BE_byte(rep + i);
    reply[23] = 0;
    for (int i = 0; i < 15; i++) text[i] = (char)read_BE_byte(buf + i);
    text[15] = 0;
    for (int i = 0; i < 23; i++)
        if (reply[i] < ' ' || reply[i] > '~') reply[i] = reply[i] ? '.' : 0;
    for (int i = 0; i < 15; i++)
        if (text[i] < ' ' || text[i] > '~') text[i] = text[i] ? '.' : 0;
    printf("[NATFEAT] the reply begins \"%s\"; NF_NAME's full name \"%s\"; %u cycles; D0-D7", reply, text, (unsigned)cycles);
    for (int i = 0; i < 8; i++) printf(" %08X", (unsigned)pjit_get_dn(i));
    printf("\n");
    check("pjit_run (TRAP #15)", v, 32 + 15);
    check("NF_ID(BUFFEE_CONTROL)", pjit_get_dn(7), pjit_natfeat_find("BUFFEE_CONTROL"));
    check("BUFFEE_CONTROL BFC_STATUS: D0", pjit_get_dn(6), BFC_OK);
    check("  the result in the block", read_BE_long(req + 40), BFC_OK);
    check("  the reply is the status", reply[0] == 'B' && reply[1] == 'u' && reply[2] == 'f', 1);
    check("NF_NAME getFullName: the length", pjit_get_dn(5), 11);
    check("  the text", text[0] == 'B' && text[7] == 'P' && text[10] == 'T' && !text[11], 1);
    check("A7 after the calls", pjit_get_dn(4), stack);
}

int main(void) {
    printf("=== Native Features, DRAM and chip RAM ===\n");
    pjit_cache_init(BUFFEE_CACHE_TOP);
    cpu->trap_exit_mask = 0x8000;
    emit_opcode_table();
    pjit_translate_from(XLAT_FROM_DEFAULT);
    *(volatile uint8_t *)0xBFE201 |= 3;
    *(volatile uint8_t *)0xBFE001 &= 0xFE; /* CIA-A: OVL off, so that chip RAM, not the ROM, is at $000000 */
    run_case("the board's DRAM", DRAM_BASE);
    run_case("chip RAM", CHIP_BASE);
    printf(bad ? "FAIL\n" : "PASS\n");
    return 0;
}
