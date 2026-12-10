/*
 * memtag_host.c -- the board's resident memory tag (platform/buffee/memtag.c) run on the golden 68000 core against a simulated exec.
 *
 * Each case builds the tag for some regions, lets exec already know some memory (chip RAM and the boards expansion.library would have added), and calls the
 * tag's init as exec's coldstart does, with A6 the ExecBase. TypeOfMem answers from what exec knows; AddMemList records the call and makes that memory known.
 * The case checks which runs were added, with what attributes, priority and name, that the init returns 0 and that it keeps the registers exec's calling
 * convention says it keeps. Exit 0 when every case passes.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "memtag.h"
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern uint32_t m68k_data_reg[8], m68k_address_reg[8], mc68k_pc, memory_base;
extern void (*WriteWord)(uint32_t, uint16_t);
extern uint16_t (*ReadWord)(uint32_t);
extern void (*WriteByte)(uint32_t, uint8_t);
extern uint8_t (*ReadByte)(uint32_t);
extern void (*mcl68k_step_hook)(void);
extern int16_t run_mcl68k(void *);
uint16_t GetIPLx(void) {
    return 0;
}
int UART0Ready(void) {
    return 0;
}
uint8_t UART0Read(void) {
    return 0;
}
void UART0Write(uint8_t c) {
    (void)c;
}

#define MS         0x1000000u /* the 68000's 16 MB */
#define TAG        0xF00100u  /* where the payload puts the tag */
#define EXECBASE   0x10000u
#define TYPEOFMEM  0x2000u /* the stubs the jump table leads to: the hook answers when the core reaches them */
#define ADDMEMLIST 0x2010u
#define START      0x1000u /* movea.l #EXECBASE,a6 ; moveq #42,d7 ; jsr init */
#define BACK       0x100Eu /* where the init returns to */

static uint8_t mem[MS];
static jmp_buf done;
static long steps;
static uint8_t rb(uint32_t a) {
    return mem[a % MS];
}
static void wb(uint32_t a, uint8_t d) {
    mem[a % MS] = d;
}
static uint16_t rw(uint32_t a) {
    a %= MS;
    return (uint16_t)(mem[a] << 8 | mem[a + 1]);
}
static void ww(uint32_t a, uint16_t d) {
    a %= MS;
    mem[a] = (uint8_t)(d >> 8);
    mem[a + 1] = (uint8_t)d;
}
static void put32(uint32_t a, uint32_t v) {
    ww(a, (uint16_t)(v >> 16));
    ww(a + 2, (uint16_t)v);
}

static struct {
    uint32_t lo, hi;
} known[16];
static int nknown;
static struct {
    uint32_t base, size, attr, pri;
    char name[16];
} added[16];
static int nadded;

static void hook(void) {
    if (mc68k_pc == BACK || ++steps > 1000000) longjmp(done, 1);
    if (mc68k_pc == TYPEOFMEM) {
        uint32_t a = m68k_address_reg[1];
        m68k_data_reg[0] = 0;
        for (int i = 0; i < nknown; i++)
            if (a >= known[i].lo && a < known[i].hi) m68k_data_reg[0] = 5;
        m68k_data_reg[1] = 0xDEAD0001;
        m68k_address_reg[0] = 0xDEAD0002;
        m68k_address_reg[1] = 0xDEAD0003; /* scratch registers, which exec may change */
    }
    if (mc68k_pc == ADDMEMLIST && nadded < 16) {
        int k = nadded++;
        added[k].base = m68k_address_reg[0];
        added[k].size = m68k_data_reg[0];
        added[k].attr = m68k_data_reg[1];
        added[k].pri = m68k_data_reg[2];
        for (int i = 0; i < 15; i++) added[k].name[i] = (char)mem[(m68k_address_reg[1] + i) % MS];
        if (nknown < 16) {
            known[nknown].lo = added[k].base + 32;
            known[nknown].hi = added[k].base + added[k].size;
            nknown++;
        } /* the MemHeader at the base */
        m68k_data_reg[0] = 0xDEAD0010;
        m68k_data_reg[1] = 0xDEAD0011;
        m68k_address_reg[0] = 0xDEAD0012;
        m68k_address_reg[1] = 0xDEAD0013;
    }
}

static int failures;

/* rg: n_rg (base, size) regions; board: n_board ranges exec knows already (base, size, its MemHeader at the base); want: n_want (base, size) AddMemList calls
 */
static void run(const char *what, int n_rg, const uint32_t *rg, int n_board, const uint32_t *board, int n_want, const uint32_t *want) {
    memtag_region_t r[MEMTAG_MAX];
    int ok;

    memset(mem, 0, MS);
    for (int i = 0; i < n_rg; i++) {
        r[i].base = rg[2 * i];
        r[i].size = rg[2 * i + 1];
    }
    (void)buffee_memtag(mem + TAG, TAG, r, (unsigned)n_rg);
    nknown = 0;
    nadded = 0;
    steps = 0;
    known[nknown].lo = 0x420;
    known[nknown].hi = 0x200000;
    nknown++; /* chip RAM */
    for (int i = 0; i < n_board; i++) {
        known[nknown].lo = board[2 * i] + 32;
        known[nknown].hi = board[2 * i] + board[2 * i + 1];
        nknown++;
    }
    put32(0, 0x80000);
    put32(4, START); /* the reset vectors: SSP, PC */
    ww(START, 0x2C7C);
    put32(START + 2, EXECBASE); /* movea.l #EXECBASE,a6 */
    ww(START + 6, 0x7E2A);      /* moveq #42,d7 */
    ww(START + 8, 0x4EB9);
    put32(START + 10, (uint32_t)rw(TAG + 22) << 16 | rw(TAG + 24)); /* jsr rt_Init */
    ww(EXECBASE - 534, 0x4EF9);
    put32(EXECBASE - 532, TYPEOFMEM); /* the library vectors: jmp to the stubs */
    ww(EXECBASE - 618, 0x4EF9);
    put32(EXECBASE - 616, ADDMEMLIST);
    ww(TYPEOFMEM, 0x4E75);
    ww(ADDMEMLIST, 0x4E75); /* rts */
    memory_base = 0;
    ReadByte = rb;
    WriteByte = wb;
    ReadWord = rw;
    WriteWord = ww;
    mcl68k_step_hook = hook;
    if (setjmp(done) == 0) run_mcl68k(0);

    ok = mc68k_pc == BACK && nadded == n_want && m68k_data_reg[0] == 0 && m68k_data_reg[7] == 42 && m68k_address_reg[6] == EXECBASE;
    for (int i = 0; i < nadded && i < n_want; i++)
        ok &=
            added[i].base == want[2 * i] && added[i].size == want[2 * i + 1] && added[i].attr == 5 && added[i].pri == 0 && !strcmp(added[i].name, "buffee.ram");
    printf("%-46s %s", what, ok ? "ok  " : "FAIL");
    for (int i = 0; i < nadded; i++) printf("  $%06X %u KB", (unsigned)added[i].base, (unsigned)(added[i].size >> 10));
    printf("\n");
    failures += !ok;
}

int main(void) {
    static const uint32_t r8[] = {0x200000, 0x800000};

    {
        static const uint32_t w[] = {0x200000, 0x800000};
        run("8 MB, nothing on the bus", 1, r8, 0, 0, 1, w);
    }
    {
        static const uint32_t b[] = {0x200000, 0x200000}, w[] = {0x400000, 0x600000};
        run("8 MB over a MiniMig core's 2 MB board", 1, r8, 1, b, 1, w);
    }
    {
        static const uint32_t b[] = {0x200000, 0x800000};
        run("8 MB over a Kipper2k's 8 MB", 1, r8, 1, b, 0, 0);
    }
    {
        static const uint32_t b[] = {0x200000, 0x80000}, w[] = {0x300000, 0x700000};
        run("8 MB over a 512 KB board", 1, r8, 1, b, 1, w);
    }
    {
        static const uint32_t b[] = {0x250000, 0x10000}, w[] = {0x300000, 0x700000};
        run("8 MB, a 64 KB board at $250000", 1, r8, 1, b, 1, w);
    }
    {
        static const uint32_t b[] = {0x400000, 0x100000}, w[] = {0x200000, 0x200000, 0x500000, 0x500000};
        run("8 MB, a 1 MB board at $400000", 1, r8, 1, b, 2, w);
    }
    {
        static const uint32_t b[] = {0x9F0000, 0x10000}, w[] = {0x200000, 0x700000};
        run("8 MB, a 64 KB board in the last megabyte", 1, r8, 1, b, 1, w);
    }
    {
        static const uint32_t r[] = {0x200000, 0x200000, 0x600000, 0x200000}, b[] = {0x600000, 0x200000}, w[] = {0x200000, 0x200000};
        run("two regions, a board over the second", 2, r, 1, b, 1, w);
    }
    run("no regions", 0, 0, 0, 0, 0, 0);
    printf(failures ? "memtag: %d case(s) FAILED\n" : "memtag: all cases pass\n", failures);
    return failures != 0;
}
