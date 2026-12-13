/*
 * rt_stub.c -- a stand-in runtime for trying the bootloader (miniboot/) on a board. It does what every later stage does with the bootloader: it turns the MMU
 * on with the platform window (window.h) at WINDOW_VA, tells the handoff where the window is, and sends its IRQ vector to the bootloader's entry there. Its
 * table maps nothing else but its own megabyte (0x402), so the bootloader's code, the handoff and every register are reached through the window or not at all:
 * an access at a physical address faults and is reported. Then it echoes the bytes the UART service hands on, takes a 10 Hz timer interrupt (DMTimer2,
 * interrupt 68) through the bootloader's entry and handoff.irq_next, prints the count once a second and feeds the watchdog. `make miniboot-stub` writes it as
 * a runtime slot image, build/miniboot/rt_stub.slot.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "handoff.h"
#include "hw.h"
#include "regs.h"

#define CM_PER_TIMER2_CLKCTRL REG(IO(CM_PRM) + 0x080)
#define CLKSEL_TIMER2_CLK     REG(IO(CM_PRM) + 0x508) /* 1: the 24 MHz crystal (survives a warm reset: set it) */
#define T2_TIOCP_CFG          REG(IO(TIMER2) + 0x10)
#define T2_IRQSTATUS_RAW      REG(IO(TIMER2) + 0x24)
#define T2_IRQSTATUS          REG(IO(TIMER2) + 0x28)
#define T2_IRQENABLE_SET      REG(IO(TIMER2) + 0x2C)
#define T2_TCLR               REG(IO(TIMER2) + 0x38)
#define T2_TCRR               REG(IO(TIMER2) + 0x3C)
#define T2_TLDR               REG(IO(TIMER2) + 0x40)
#define T2_TWPS               REG(IO(TIMER2) + 0x48) /* writes still posted */
#define INT_TIMER2            68u

#define SECTION_RAM (2u | 3u << 10 | 1u << 12) /* a section: full access, normal memory, not cached */

extern void stub_irq(void);
extern void stub_mmu_on(uint32_t *l1);
unsigned stub_window; /* IO_WINDOW (mk/miniboot.mk) */
static volatile uint32_t stub_ticks;
static uint32_t l1[4096] __attribute__((aligned(16384)));
static uint32_t l2[256] __attribute__((aligned(1024)));

/* interrupt 68, from stub_irq (rt_stub_start.S) */
void stub_tick(void) {
    T2_IRQSTATUS = 2; /* the overflow */
    stub_ticks++;
    INTC_CONTROL = CONTROL_NEWIRQAGR;
}

/* an exception (rt_stub_start.S): what, where, and the fault's address and status */
void stub_fault(uint32_t kind, uint32_t pc, uint32_t far, uint32_t fsr) {
    uart_printf("\nruntime stub: exception %u at %x, address %x, status %x; the watchdog resets the board\n", kind, pc, far, fsr);
    for (;;) ;
}

static int getc_ring(handoff_t *h) {
    uint32_t t = h->tail;
    if (t == h->head) return -1;
    int c = h->ring[t & (HANDOFF_RING - 1)];
    h->tail = t + 1;
    return c;
}

void stub_main(handoff_t *hp) {
    uint32_t t0, sec = 0;

    if (hp->magic != HANDOFF_MAGIC || hp->version != HANDOFF_VERSION) {
        uart_puts("runtime stub: no handoff\n");
        for (;;) ;
    }
    hp->stage = STAGE_RUNTIME;
    uart_printf("runtime stub: slot %u, reset cause %x, bootloader %s\n", hp->rt_slot, hp->rstst, hp->build);

    /* its own megabyte and the window: nothing else */
    l1[0x402] = 0x40200000u | SECTION_RAM;
    window_l2(l2);
    l1[WINDOW_VA >> 20] = WINDOW_L1(l2);
    handoff_t *h = (handoff_t *)(WINDOW_VA + WINDOW_SRAM((uintptr_t)hp));
    stub_mmu_on(l1); /* (IRQs are masked from the entry on: the window and its address change together) */
    h->window = WINDOW_VA;
    stub_window = WINDOW_VA;
    __asm__ volatile("cpsie i" ::: "memory");
    uart_printf("runtime stub: the MMU on, the window at %x, the handoff at %x\n", WINDOW_VA, (uint32_t)(uintptr_t)h);
    wdt_start(); /* again, through the window: the debugger that put the stub here stops the watchdog while the core is halted */

    CLKSEL_TIMER2_CLK = 1;
    CM_PER_TIMER2_CLKCTRL = CLKCTRL_ENABLE;
    while (CM_PER_TIMER2_CLKCTRL & CLKCTRL_IDLEST) ;
    T2_TIOCP_CFG = 1; /* soft reset */
    while (T2_TIOCP_CFG & 1) ;
    T2_TLDR = 0u - 2400000u; /* 0.1 s on the 24 MHz crystal */
    while (T2_TWPS) ;
    T2_TCRR = 0u - 2400000u;
    while (T2_TWPS) ;
    T2_IRQENABLE_SET = 2;
    h->irq_next = (uint32_t)(uintptr_t)stub_irq;
    INTC_ILR(INT_TIMER2) = 1u << 2; /* IRQ, priority 1: below the UART's */
    INTC_MIR_CLEAR(INT_TIMER2 >> 5) = 1u << (INT_TIMER2 & 31);
    T2_TCLR = 3; /* start, auto-reload */
    while (T2_TWPS) ;

    t0 = ticks();
    for (;;) {
        int c = getc_ring(h);
        if (c >= 0) uart_printf("<%c>", c);
        if (ms_since(t0) >= 1000) {
            t0 = ticks();
            uart_printf("runtime stub: %u s, %u ticks (timer %x, raw %x)\n", ++sec, stub_ticks, T2_TCRR, T2_IRQSTATUS_RAW);
        }
        wdt_feed();
    }
}
