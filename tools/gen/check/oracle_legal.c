/* Which of the 65,536 opcode words the 68000 oracle (golden/mcl68k.c, Ted Fried's interpreter) takes as illegal: every word is run once, in supervisor mode,
 * from a clean state, with extension words of $8000 after it (a brief extension word with A0 as index, and the trace bit for STOP's new SR, so that STOP
 * does not wait for an interrupt), every exception vector pointing at an address of its own. After the instruction the program counter says which vector,
 * if any, the instruction took. stdout: one line per word whose instruction took the illegal-instruction (4), line A (10) or line F (11) vector: "op vector",
 * both hex. tools/gen/check/legal_test.py compares it with tools/gen/isa.py. */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
extern uint32_t mc68k_pc, memory_base;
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
#define MS       0x100000
#define HANDLERS 0x20000 /* vector v points at HANDLERS + 4v */
static uint8_t mem[MS];
static jmp_buf jb;
static int steps;
static uint32_t after;
static uint8_t rb(uint32_t a) {
    return mem[a % MS];
}
static void wb(uint32_t a, uint8_t d) {
    mem[a % MS] = d;
}
static uint16_t rw(uint32_t a) {
    a %= MS;
    return mem[a] << 8 | mem[a + 1];
}
static void ww(uint32_t a, uint16_t d) {
    a %= MS;
    mem[a] = d >> 8;
    mem[a + 1] = d;
}
static void w32(uint32_t a, uint32_t v) {
    ww(a, v >> 16);
    ww(a + 2, v);
}
static void step(void) {
    if (steps++) {
        after = mc68k_pc;
        longjmp(jb, 1);
    }
}
int main(void) {
    for (unsigned op = 0; op < 65536; op++) {
        memset(mem, 0, MS);
        w32(0, 0x80000);
        w32(4, 0x1000); /* SSP, PC */
        for (unsigned v = 2; v < 256; v++) w32(4 * v, HANDLERS + 4 * v);
        ww(0x1000, op);
        for (unsigned k = 1; k <= 5; k++) ww(0x1000 + 2 * k, 0x8000);
        memory_base = 0;
        ReadByte = rb;
        WriteByte = wb;
        ReadWord = rw;
        WriteWord = ww;
        mcl68k_step_hook = step;
        steps = 0;
        if (setjmp(jb) == 0) run_mcl68k(0);
        if (after == HANDLERS + 4 * 4 || after == HANDLERS + 4 * 10 || after == HANDLERS + 4 * 11) printf("%04x %x\n", op, (after - HANDLERS) / 4);
    }
    return 0;
}
