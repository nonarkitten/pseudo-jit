/*
 * window.h -- the platform window (docs/buffee/BOOT_STAGES.md): one megabyte of the ARM's virtual address space that holds the on-chip RAM and every
 * peripheral a stage may use, in 4 KB pages at fixed offsets. Code in the on-chip RAM reaches any register at a fixed distance from itself, so the same code
 * runs wherever a stage maps the window: the bootloader's UART service runs under every stage, and PJIT calls the runtime's code in place. The offsets never
 * change; a later stage may map more pages, only in the offsets this list leaves free.
 *
 * A stage that maps the window puts it at WINDOW_VA: the guest's 24-bit address space repeats over the 4 GB, and the window is one of the megabytes where that
 * repetition breaks (platform/buffee/buffee.h).
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#ifndef WINDOW_H
#define WINDOW_H
#include <stdint.h>

#define WINDOW_VA   0x1FF00000u
#define WINDOW_SIZE 0x100000u

/* X(name, offset in the window, physical address, 4 KB pages, kind): RAM is normal memory that holds code, IO a peripheral's registers (device memory, never
   executed). The physical ranges are the AM335x TRM's (SPRUH73), section 2.1. */
#define WINDOW_PAGES(X) \
    X(SRAM,     0x00000, 0x402F0000, 32, RAM) /* the internal SRAM and OCMC0: 0x402F0000-0x4030FFFF */ \
    X(CM_PRM,   0x20000, 0x44E00000, 2, IO)   /* the clock and power-reset modules */ \
    X(TIMER0,   0x22000, 0x44E05000, 1, IO) \
    X(GPIO0,    0x23000, 0x44E07000, 1, IO) \
    X(UART0,    0x24000, 0x44E09000, 1, IO) \
    X(I2C0,     0x25000, 0x44E0B000, 1, IO) \
    X(ADC_TSC,  0x26000, 0x44E0D000, 2, IO) \
    X(CONTROL,  0x28000, 0x44E10000, 3, IO)   /* the control module (the pads) and the DDR PHY after it */ \
    X(TIMER1MS, 0x2B000, 0x44E31000, 1, IO) \
    X(WDT1,     0x2C000, 0x44E35000, 1, IO) \
    X(RTC,      0x2D000, 0x44E3E000, 1, IO) \
    X(UART1,    0x2E000, 0x48022000, 1, IO) \
    X(UART2,    0x2F000, 0x48024000, 1, IO) \
    X(I2C1,     0x30000, 0x4802A000, 1, IO) \
    X(MCSPI0,   0x31000, 0x48030000, 1, IO) \
    X(MCASP0,   0x32000, 0x48038000, 2, IO) \
    X(MCASP1,   0x34000, 0x4803C000, 2, IO) \
    X(TIMER2,   0x36000, 0x48040000, 1, IO) \
    X(TIMER3,   0x37000, 0x48042000, 1, IO) \
    X(TIMER4,   0x38000, 0x48044000, 1, IO) \
    X(TIMER5,   0x39000, 0x48046000, 1, IO) \
    X(TIMER6,   0x3A000, 0x48048000, 1, IO) \
    X(TIMER7,   0x3B000, 0x4804A000, 1, IO) \
    X(GPIO1,    0x3C000, 0x4804C000, 1, IO) \
    X(MMC0,     0x3D000, 0x48060000, 1, IO) \
    X(ELM,      0x3E000, 0x48080000, 1, IO) \
    X(MAILBOX0, 0x3F000, 0x480C8000, 1, IO) \
    X(SPINLOCK, 0x40000, 0x480CA000, 1, IO) \
    X(I2C2,     0x41000, 0x4819C000, 1, IO) \
    X(MCSPI1,   0x42000, 0x481A0000, 1, IO) \
    X(UART3,    0x43000, 0x481A6000, 1, IO) \
    X(UART4,    0x44000, 0x481A8000, 1, IO) \
    X(UART5,    0x45000, 0x481AA000, 1, IO) \
    X(GPIO2,    0x46000, 0x481AC000, 1, IO) \
    X(GPIO3,    0x47000, 0x481AE000, 1, IO) \
    X(DCAN0,    0x48000, 0x481CC000, 2, IO) \
    X(DCAN1,    0x4A000, 0x481D0000, 2, IO) \
    X(MMC1,     0x4C000, 0x481D8000, 1, IO) \
    X(INTC,     0x4D000, 0x48200000, 1, IO) \
    X(PWMSS0,   0x4E000, 0x48300000, 1, IO) \
    X(PWMSS1,   0x4F000, 0x48302000, 1, IO) \
    X(PWMSS2,   0x50000, 0x48304000, 1, IO) \
    X(TPCC,     0x51000, 0x49000000, 6, IO)   /* EDMA: its registers and the PaRAM */ \
    X(TPTC0,    0x57000, 0x49800000, 1, IO) \
    X(TPTC1,    0x58000, 0x49900000, 1, IO) \
    X(TPTC2,    0x59000, 0x49A00000, 1, IO) \
    X(MMC2,     0x5A000, 0x47810000, 1, IO) \
    X(USB,      0x5B000, 0x47400000, 5, IO)   /* the USB subsystem up to its queue manager */ \
    X(EMIF,     0x60000, 0x4C000000, 1, IO) \
    X(GPMC,     0x61000, 0x50000000, 1, IO) \
    X(PRUSS,    0x62000, 0x4A300000, 58, IO)  /* the PRU subsystem: its RAMs and registers up to PRU1's instruction RAM */
/* 0x9C000-0xFFFFF: free */

#define WINDOW_OFF_(name, off, pa, n, kind) WIN_##name = off,
#define WINDOW_PA_(name, off, pa, n, kind)  WIN_PA_##name = pa,
enum { WINDOW_PAGES(WINDOW_OFF_) };
enum { WINDOW_PAGES(WINDOW_PA_) };
#undef WINDOW_OFF_
#undef WINDOW_PA_

/* where a physical address in the on-chip RAM lies in the window */
#define WINDOW_SRAM(pa) ((pa) - WIN_PA_SRAM + WIN_SRAM)

/* the first-level descriptor of the window's megabyte (domain 0), given the physical address of its second-level table (1 KB, 1 KB aligned) */
#define WINDOW_L1(l2_pa) ((uint32_t)(l2_pa) | 1u)

/* fills a second-level table with the window's pages (window.c) */
void window_l2(uint32_t l2[256]);

#endif
