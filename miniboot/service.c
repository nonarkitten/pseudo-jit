/*
 * service.c -- the UART service (docs/buffee/BOOT_STAGES.md). UART0's receive interrupt reaches it through the bootloader's IRQ entry (start.S), which every
 * stage keeps, in whatever mapping that stage runs: the code is position-independent and reaches the registers through regs.h's IO(). Each byte goes
 * through the frame parser (frame.c); the bytes that are not part of a frame go into the handoff's ring, which the stages read. A command is acknowledged with
 * a line before it acts. Everything but the status line ends in a reset of the board, so a command may break whatever the interrupted code was doing with the flash.
 * The frames it does not know itself go to the running stage through the handoff (the settings' frames among them), which answers them.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "frame.h"
#include "handoff.h"
#include "hw.h"
#include "regs.h"

extern handoff_t handoff;

_Static_assert(WIN_INTC == 0x4D000, "start.S: INTC_WIN");

static uint16_t pending; /* BX / XX: the command of the frame just before, while nothing else has come between */
static int passed;       /* a byte was handed on since the last frame */

static void to_ring(uint8_t b) {
    uint32_t h = handoff.head;
    if (h - handoff.tail < HANDOFF_RING) {
        handoff.ring[h & (HANDOFF_RING - 1)] = b;
        handoff.head = h + 1;
    }
    passed = 1;
}

/* the bytes the parser holds, into the ring (an XMODEM receiver whose line went quiet: frame.h) */
void ring_release(void) {
    __asm__ volatile("cpsid i" ::: "memory");
    frame_release(&handoff.frame, to_ring);
    __asm__ volatile("cpsie i" ::: "memory");
}

int ring_getc(void) {
    uint32_t t = handoff.tail;
    if (t == handoff.head) return -1;
    int c = handoff.ring[t & (HANDOFF_RING - 1)];
    handoff.tail = t + 1;
    return c;
}

/* (no tables of strings: their pointers would be absolute addresses, wrong in the window) */
static const char *state_name(const slot_view_t *v) {
    if (!v->valid) return "empty";
    if (v->bad) return "bad";
    if (v->good) return "good";
    switch (v->tries) {
    case 0: return "untested";
    case 1: return "try1";
    case 2: return "try2";
    default: return "try3";
    }
}

static const char *stage_name(uint32_t s) {
    return s == STAGE_BOOT ? "boot" : s == STAGE_RUNTIME ? "runtime" : s == STAGE_PJIT ? "pjit" : "?";
}

static void report(const char *name, const slot_report_t *r, int n) {
    uart_printf(" %s%d=%s", name, n + 1, state_name(&r->view[n]));
    if (r->view[n].valid) uart_printf("(%s)", r->build[n]);
}

static void status(void) {
    uint32_t r = handoff.rstst;
    uart_printf("ST stage=%s rst=%s rt=%u pj=%u", stage_name(handoff.stage),
                r & RSTST_POWER_ON ? "cold" : r & RSTST_WDT1 ? "watchdog" : r & RSTST_WARM_SW ? "board" : r & RSTST_EXTERNAL ? "external"
                                                                     : r & RSTST_ICEPICK  ? "jtag" : "other",
                handoff.rt_slot, handoff.pjit_slot);
    report("rt", &handoff.rt, 0);
    report("rt", &handoff.rt, 1);
    report("pj", &handoff.pjit, 0);
    report("pj", &handoff.pjit, 1);
    uart_printf(" boot=%s\n", handoff.build);
}

static void act(uint16_t cmd) __attribute__((noreturn));
static void act(uint16_t cmd) {
    spi_abort(); /* the interrupted code may have been in the middle of a transfer; a program or erase it started still finishes first */
    switch (cmd) {
    case FRAME_CMD('P', '1'): flash_erase4k(SLOT_PJIT1_OFF); break;
    case FRAME_CMD('P', '2'): flash_erase4k(SLOT_PJIT2_OFF); break;
    case FRAME_CMD('U', '1'): flash_erase4k(SLOT_RT1_OFF); break;
    case FRAME_CMD('U', '2'): flash_erase4k(SLOT_RT2_OFF); break;
    case FRAME_CMD('B', 'X'): flash_erase(SLOT_BOOT_OFF, SLOT_BOOT_MAX); break;
    case FRAME_CMD('X', 'X'): flash_erase(0, SLOT_BOOT_END); break;
    default: break; /* RS */
    }
    uart_puts("RESET\n");
    board_reset();
}

/* The bootloader's own frames: ST, RS, the slots' erases, BX and XX (twice). Every other frame is for the running stage: the service leaves it in the handoff
   (the newest wins) and the stage answers it, but for RN and EX, which the service answers as it hands them on. */
static int own(uint16_t cmd) {
    return cmd == FRAME_CMD('R', 'S') || cmd == FRAME_CMD('P', '1') || cmd == FRAME_CMD('P', '2') || cmd == FRAME_CMD('U', '1') || cmd == FRAME_CMD('U', '2') ||
           cmd == FRAME_CMD('B', 'X') || cmd == FRAME_CMD('X', 'X');
}

static void command(uint16_t cmd) {
    char a = (char)(cmd >> 8), b = (char)cmd;
    int twice = cmd == FRAME_CMD('B', 'X') || cmd == FRAME_CMD('X', 'X');

    if (cmd == FRAME_CMD('S', 'T')) {
        status();
        return;
    }
    if (!own(cmd)) {
        if (handoff.stage == STAGE_BOOT) {
            uart_printf("?? %c%c\n", a, b);
            return;
        }
        handoff.request = cmd;
        if (cmd == FRAME_CMD('R', 'N') || cmd == FRAME_CMD('E', 'X')) uart_printf("OK %c%c\n", a, b);
        return;
    }
    if (twice && pending != cmd) { /* the first of two */
        pending = cmd;
        uart_printf("AGAIN %c%c\n", a, b);
        return;
    }
    uart_printf("OK %c%c\n", a, b);
    act(cmd);
}

/* interrupt 72: called from start.S's IRQ entry on the bootloader's stack */
void uart_service(void) {
    while (UART_LSR & LSR_RX_DATA) {
        passed = 0;
        uint16_t cmd = frame_feed(&handoff.frame, (uint8_t)UART_RHR, to_ring);
        if (passed) pending = 0; /* something came between the two frames */
        if (cmd) command(cmd);
    }
    INTC_CONTROL = CONTROL_NEWIRQAGR;
}

void service_start(void) {
    INTC_SYSCONFIG = 2; /* soft reset: no interrupt the ROM left behind */
    while (!(INTC_SYSSTATUS & 1)) ;
    INTC_ILR(INT_UART0) = 0; /* IRQ, the highest priority */
    INTC_MIR_CLEAR(INT_UART0 >> 5) = 1u << (INT_UART0 & 31);
    UART_IER = IER_RHR; /* the receive interrupt (and its time-out) */
    __asm__ volatile("cpsie i" ::: "memory");
}
