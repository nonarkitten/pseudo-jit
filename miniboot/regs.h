/*
 * regs.h -- the AM335x registers the bootloader touches (addresses and fields from the AM335x Technical Reference Manual, SPRUH73). Each is reached through
 * IO(): at its physical address while the MMU is off, through the platform window (window.h) once a stage has mapped it and said where (handoff.window).
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#ifndef REGS_H
#define REGS_H
#include <stdint.h>
#include "window.h"

#define REG(a) (*(volatile uint32_t *)(a))

/* A peripheral's base, from its name in window.h: IO_WINDOW is where the running stage has put the window (0: the MMU is off, the physical address). The
   bootloader reads it from the handoff; another image names its own variable (IO_WINDOW_VAR). Reading it as an unsigned int, which a register store (uint32_t, an
   unsigned long on the ARM) cannot alias, lets the compiler read it once per function rather than once per access. */
#ifdef MB_WINDOWED
#include "handoff.h"
extern handoff_t handoff;
#define IO_WINDOW (*(const unsigned *)&handoff.window)
#elif defined IO_WINDOW_VAR
extern unsigned IO_WINDOW_VAR;
#define IO_WINDOW IO_WINDOW_VAR
#endif
#ifndef IO_WINDOW
#define IO_WINDOW 0u
#endif
#define IO(name) (IO_WINDOW ? IO_WINDOW + WIN_##name : (unsigned)WIN_PA_##name)

/* clocks */
#define CM_PER_SPI0_CLKCTRL   REG(IO(CM_PRM) + 0x04C)
#define CM_PER_GPIO2_CLKCTRL  REG(IO(CM_PRM) + 0x0B0)
#define CM_WKUP_UART0_CLKCTRL REG(IO(CM_PRM) + 0x4B4)
#define CM_WKUP_TIMER1_CLKCTRL REG(IO(CM_PRM) + 0x4C4)
#define CLKCTRL_ENABLE        2u
#define CLKCTRL_IDLEST        (3u << 16)

/* resets */
#define PRM_RSTCTRL           REG(IO(CM_PRM) + 0xF00)
#define PRM_RSTST             REG(IO(CM_PRM) + 0xF08)
#define RSTCTRL_WARM_SW       (1u << 0)
#define RSTST_POWER_ON        (1u << 0)        /* power-on, or a cold software reset */
#define RSTST_WARM_SW         (1u << 1)
#define RSTST_WDT1            (1u << 4)
#define RSTST_EXTERNAL        (1u << 5)
#define RSTST_ICEPICK         (1u << 9)

/* the pads (control module) */
#define CONF_UART0_RXD        REG(IO(CONTROL) + 0x970)
#define CONF_UART0_TXD        REG(IO(CONTROL) + 0x974)
#define CONF_SPI0_SCLK        REG(IO(CONTROL) + 0x950)
#define CONF_SPI0_D0          REG(IO(CONTROL) + 0x954)
#define CONF_SPI0_D1          REG(IO(CONTROL) + 0x958)
#define CONF_SPI0_CS0         REG(IO(CONTROL) + 0x95C)
#define PAD_RXACTIVE          (1u << 5)
#define PAD_PULLUP            (1u << 4)
#define PAD_PULL_OFF          (1u << 3)

/* GPIO2: bit 2 is ball M1 (GPMC_ADVN_ALE, its pad in GPIO mode with the pull-up from reset), the GreenPAK's supply on a v0.8 or later */
#define GPIO2_OE         REG(IO(GPIO2) + 0x134)
#define GPIO2_SETDATAOUT REG(IO(GPIO2) + 0x194)
#define GP_SUPPLY        (1u << 2)

/* UART0 (8-bit registers at word spacing) */
#define UART0_BASE            IO(UART0)
#define UART_RHR              REG(UART0_BASE + 0x00) /* also THR, DLL */
#define UART_IER              REG(UART0_BASE + 0x04) /* also DLH */
#define UART_FCR              REG(UART0_BASE + 0x08) /* also IIR */
#define UART_LCR              REG(UART0_BASE + 0x0C)
#define UART_MCR              REG(UART0_BASE + 0x10)
#define UART_LSR              REG(UART0_BASE + 0x14)
#define UART_MDR1             REG(UART0_BASE + 0x20)
#define UART_SSR              REG(UART0_BASE + 0x44)
#define UART_SYSC             REG(UART0_BASE + 0x54)
#define UART_SYSS             REG(UART0_BASE + 0x58)
#define LSR_RX_DATA           (1u << 0)
#define LSR_TX_EMPTY          (1u << 6)
#define SSR_TX_FULL           (1u << 0)
#define IER_RHR               (1u << 0)

/* the 1 ms timer, free running on the 24 MHz crystal */
#define TIMER1_BASE           IO(TIMER1MS)
#define TIMER1_TIOCP_CFG      REG(TIMER1_BASE + 0x10)
#define TIMER1_TISTAT         REG(TIMER1_BASE + 0x14)
#define TIMER1_TCLR           REG(TIMER1_BASE + 0x24)
#define TIMER1_TCRR           REG(TIMER1_BASE + 0x28)
#define TIMER1_TLDR           REG(TIMER1_BASE + 0x2C)
#define TICKS_PER_MS          24000u

/* the watchdog WDT1, on the 32,768 Hz clock (CLKSEL_WDT1_CLK keeps its reset value: the PER divider, not the RC oscillator) */
#define WDT1_BASE             IO(WDT1)
#define WDT_WCLR              REG(WDT1_BASE + 0x24)
#define WDT_WCRR              REG(WDT1_BASE + 0x28)
#define WDT_WLDR              REG(WDT1_BASE + 0x2C)
#define WDT_WTGR              REG(WDT1_BASE + 0x30)
#define WDT_WWPS              REG(WDT1_BASE + 0x34)
#define WDT_WSPR              REG(WDT1_BASE + 0x48)
#define WDT_TIMEOUT_TICKS     49152u /* 1.5 s */

/* McSPI0, channel 0: the SPI flash */
#define SPI0_BASE             IO(MCSPI0)
#define SPI_SYSCONFIG         REG(SPI0_BASE + 0x110)
#define SPI_SYSSTATUS         REG(SPI0_BASE + 0x114)
#define SPI_MODULCTRL         REG(SPI0_BASE + 0x128)
#define SPI_CH0CONF           REG(SPI0_BASE + 0x12C)
#define SPI_CH0STAT           REG(SPI0_BASE + 0x130)
#define SPI_CH0CTRL           REG(SPI0_BASE + 0x134)
#define SPI_TX0               REG(SPI0_BASE + 0x138)
#define SPI_RX0               REG(SPI0_BASE + 0x13C)
#define SPI_XFERLEVEL         REG(SPI0_BASE + 0x17C)
#define STAT_RXS              (1u << 0)
#define STAT_TXS              (1u << 1)
#define CONF_FORCE            (1u << 20)
#define CONF_TURBO            (1u << 19)

/* the interrupt controller */
#define INTC_BASE             IO(INTC)
#define INTC_SYSCONFIG        REG(INTC_BASE + 0x10)
#define INTC_SYSSTATUS        REG(INTC_BASE + 0x14)
#define INTC_CONTROL          REG(INTC_BASE + 0x48)
#define INTC_MIR_CLEAR(n)     REG(INTC_BASE + 0x88 + 0x20 * (n))
#define INTC_MIR_SET(n)       REG(INTC_BASE + 0x8C + 0x20 * (n))
#define INTC_ILR(n)           REG(INTC_BASE + 0x100 + 4 * (n))
#define CONTROL_NEWIRQAGR     (1u << 0)
#define INT_UART0             72u

#endif
