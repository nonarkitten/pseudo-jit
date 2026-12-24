/*
 * stage.c -- the runtime's place in the staged boot (docs/buffee/BOOT_STAGES.md). The bootloader starts it with the MMU off, IRQs on and r0 pointing at
 * the handoff. The bootloader keeps UART0, the interrupt controller's setup and the watchdog: the runtime sends its IRQ vector to the bootloader's IRQ entry,
 * which serves the UART and passes every other interrupt on to IRQ_Handler (clib/init.s); it reads the console from the handoff's ring and feeds the
 * watchdog in its long waits. The runtime's page table maps the on-chip RAM and the peripherals at their physical addresses, so the handoff's window stays 0.
 *
 * A debugger that starts the runtime (r0 = JTAG_MAGIC, request.h) leaves no bootloader in front of it: the runtime then stops the watchdog the ROM left
 * running and keeps everything to itself, as 1.1's bootloader did.
 *
 * Copyright (c) 2026 the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include <stdio.h>
#include "stage.h"
#include "flash.h"
#include "request.h"
#include "main.h"
#include "settings_set.h"

#define R32(a)          (*(volatile uint32_t*)(a))
#define WDT1            0x44E35000u
#define WDT_WWPS        (WDT1 + 0x34)
#define WDT_WTGR        (WDT1 + 0x30)
#define WDT_WSPR        (WDT1 + 0x48)
#define BOOT_IRQ_ENTRY  0x4030C018u     /* the bootloader's IRQ entry at its physical address (the runtime's map is the identity) */
#define BOOT_RAM        0x4030C000u
#define BOOT_RAM_END    0x40310000u

extern void IRQ_Handler(void);
extern volatile uint32_t irq_target;    /* clib/init.s: where the IRQ vector goes */

handoff_t *stage_ho;

void StageStart(void) {
    uint32_t r0 = jtag_entry[0];
    handoff_t *h = (handoff_t*)r0;

    if (r0 >= BOOT_RAM && r0 <= BOOT_RAM_END - sizeof *h && !(r0 & 3) && h->magic == HANDOFF_MAGIC && h->version == HANDOFF_VERSION) {
        stage_ho = h;
        h->stage = STAGE_RUNTIME;
        h->irq_next = (uint32_t)IRQ_Handler;
        irq_target = BOOT_IRQ_ENTRY;
        asm volatile("dsb; cpsie i" ::: "memory");      /* the UART service again (the entry masked IRQ while it set up the stacks) */
        return;
    }
    R32(WDT_WSPR) = 0xAAAA;                             /* no bootloader: the ROM's watchdog off */
    while (R32(WDT_WWPS)) ;
    R32(WDT_WSPR) = 0x5555;
    while (R32(WDT_WWPS)) ;
}

void WatchdogFeed(void) {
    static uint32_t n;

    if (!stage_ho || (R32(WDT_WWPS) & (1u << 3))) return;  /* the last trigger is still on its way: fed enough */
    R32(WDT_WTGR) = ++n;                                    /* any new value reloads the counter */
}

void StageGood(void) {
    uint32_t off;
    uint8_t good, zero = 0;
    int k;

    if (!stage_ho || (stage_ho->rt_slot != 1 && stage_ho->rt_slot != 2)) return;
    k = (int)stage_ho->rt_slot - 1;
    off = k ? SLOT_RT2_OFF : SLOT_RT1_OFF;
    ReadSPIBlock(off + SLOT_AT_GOOD, &good, 1);
    if (good != 0) WriteSPIBlock(off + SLOT_AT_GOOD, &zero, 1);
    stage_ho->rt.view[k].good = 1;
}

static const char* state_name(const slot_view_t* v) {
    return !v->valid ? "empty" : v->bad ? "bad" : v->good ? "good" : v->tries ? "on trial" : "untested";
}

void StageNote(void) {
    uint32_t r = stage_ho->rstst;

    printf("reset: %s; bootloader %s; runtime 1 %s, 2 %s\n",
           r & 1 ? "power-on or cold" : r & 0x10 ? "watchdog" : r & 2 ? "the board's own" : r & 0x20 ? "external" : r & 0x200 ? "debugger" : "other",
           stage_ho->build, state_name((const slot_view_t*)&stage_ho->rt.view[0]), state_name((const slot_view_t*)&stage_ho->rt.view[1]));
}

static void put_ring(uint8_t b) {
    uint32_t h = stage_ho->head;

    if (h - stage_ho->tail < HANDOFF_RING) {
        stage_ho->ring[h & (HANDOFF_RING - 1)] = b;
        stage_ho->head = h + 1;
    }
}

void StageRelease(void) {
    uint32_t cpsr;

    if (!stage_ho) return;
    asm volatile("mrs %0, cpsr; cpsid i" : "=r"(cpsr) :: "memory");
    frame_release((frame_t*)&stage_ho->frame, put_ring);
    if (!(cpsr & 0x80)) asm volatile("cpsie i" ::: "memory");
}

int StageGetc(void) {
    uint32_t t;
    int c;

    if (!stage_ho) return -1;
    t = stage_ho->tail;
    if (t == stage_ho->head) return -1;
    c = stage_ho->ring[t & (HANDOFF_RING - 1)];
    stage_ho->tail = t + 1;
    return c;
}

void StageFrame(void) {
    uint32_t r = stage_ho ? stage_ho->request : 0;

    if (!r || r == FRAME_CMD('R', 'N') || r == FRAME_CMD('E', 'X')) return;
    stage_ho->request = 0;
    if (!SettingsFrame((uint16_t)r, boot.eeprom != CFG_NO_EEPROM)) printf("?? %c%c\n", (char)(r >> 8), (char)r);
}
