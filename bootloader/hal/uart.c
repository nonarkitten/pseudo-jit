/*
 * uart.c -- UART0, the console: polled output and a receive ring. Under the staged boot's bootloader the UART is the bootloader's (src/stage.c): its
 * service fills the handoff's ring and the runtime reads that; started from a debugger, the runtime sets the UART up and fills its own ring from the FIFO.
 *
 * Copyright (c) 2021-2026 the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include <stdio.h>
#include <stdint.h>
#include "irq.h"
#include <string.h>

#include "pinmux.h"
#include "am335x_regs.h"
#include "stage.h"

void InitUART0(int baud) {
    if (stage_ho) return;               /* the bootloader's: set up, its receive interrupt on */
    static const pin_muxing_t uart_pins[] = {
        { PINMUX_CONF_UART0_RXD, (PIN_CFG_INEN | PIN_CFG_PDIS | PIN_CFG_M0) },
        { PINMUX_CONF_UART0_TXD, (PIN_CFG_PDIS | PIN_CFG_M0) },
        { 0xFFFFFFFF, 0xFFFFFFFF },
    };
    /*Enable Func Clock*/
    CM_WKUP_UART0_CLKCTRL->BIT.MODULEMODE = 2;
    /*Wait clocks to get active*/
    while(CM_WKUP_UART0_CLKCTRL->BIT.IDLEST);

    CONF_UART0_RXD->LONG = 0x70;
    CONF_UART0_TXD->LONG = 0x58;

    /*Reset UART*/
    UART0_SYSC->BIT.SOFTRESET = 1;
    while(UART0_SYSS->BIT.RESETDONE == 0);

    float div = 48000000.0f/(16.0f*(float)baud);
    unsigned int intdiv = (unsigned int) div;

    UART0_IER->BYTE =  0x00;         // Disable interrupts
    UART0_MDR1->BYTE = 0x07;         // Disable mode select

    UART0_LCR->BYTE =  ~(0x7C);      // Divisor latch enable, access DLL DHL, set UART as 8bit
    UART0_DLL->BYTE =  0x00;         // DLL = 0
    UART0_DLH->BYTE =  0x00;         // DLH = 0
    UART0_LCR->BYTE =  0x03;         // Set UART 8-bit

    UART0_MCR->BYTE =  0x03;         // Force /rts & /drt to active (low)
    UART0_IIR->BYTE =  0x07;         // Clear FIFOs and enable them

    UART0_LCR->BYTE =  ~(0x7C);      // Divisor latch enable, access DLL DHL, set UART as 8bit
    UART0_DLL->BYTE =  (intdiv & 0xFF);         // DLL = 0
    UART0_DLH->BYTE =  ((intdiv >> 8) & 0x3F);         // DLH = 0
    UART0_LCR->BYTE =  0x03;         // Set UART 8-bit

    UART0_MDR1->BYTE = 0;            // UART 16x oversampleing

    config_mux(uart_pins);
}

void UART0Write(int c) {
    while(UART0_SSR->BIT.TX_FIFO_FULL);
    UART0_THR->BYTE = (uint8_t)c;
}

/* Receive side: a ring filled from the bootloader's ring or, without a bootloader, from the FIFO, by the UART interrupt (INTC 72) and, when interrupts are
 * not on yet, by every read. */
#define RING 512
static volatile uint8_t ring[RING];
static volatile uint16_t rhead, rtail;

static void put(uint8_t c) {
    uint16_t n = (rhead + 1) % RING;
    if(n != rtail) { ring[rhead] = c; rhead = n; }
}

static void rx_drain(void) {
    int c;
    if(stage_ho) { while((c = StageGetc()) >= 0) put((uint8_t)c); return; }
    while(UART0_LSR->BIT.RX_FIFO_E) put(UART0_RHR->BYTE);
}

void UART0IRQ(void) { rx_drain(); }

void InitUART0IRQ(void) {
    if (stage_ho) return;
    UART0_IER->BYTE = 0x01;                 /* RHR interrupt (the receive time-out interrupt rides on it) */
}

static void drain_masked(void) {
    uint32_t cpsr; asm volatile("mrs %0, cpsr; cpsid i" : "=r"(cpsr) :: "memory");
    rx_drain();
    if(!(cpsr & 0x80)) asm volatile("cpsie i" ::: "memory");
}

int UART0Ready(void) {
    drain_masked();
    return rhead != rtail;
}

void UART0Flush(void) {
    drain_masked();
    rtail = rhead;
}

int UART0Getkey(void) {
    drain_masked();
    if(rhead == rtail) return -1;
    uint8_t c = ring[rtail]; rtail = (rtail + 1) % RING;
    return c;
}

char UART0Read(void) {
    int c;
    while((c = UART0Getkey()) < 0) {
        IRQPoll();                          /* the idle loop: a safe point */
        WatchdogFeed();
    }
    return c;
}
