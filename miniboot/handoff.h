/*
 * handoff.h -- what the bootloader hands the runtime (r0 at its entry, a physical address) and keeps for the stages after it: the reset cause, the slots each
 * stage started, the states it found, the UART service's receive ring, where the running stage has put the platform window. It lives in the bootloader's own
 * RAM and holds no pointers, so it reads the same through the window (window.h) as at its physical address.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#ifndef HANDOFF_H
#define HANDOFF_H

#define HANDOFF_AT_WINDOW   184 /* (for start.S) */
#define HANDOFF_AT_IRQ_NEXT 188

#ifndef __ASSEMBLER__
#include <stddef.h>
#include <stdint.h>
#include "frame.h"
#include "slot.h"

#define HANDOFF_MAGIC   0x544F424Du /* 'MBOT' */
#define HANDOFF_VERSION 4u
#define HANDOFF_RING    2048u /* a power of two, more than an XMODEM-1K block */

enum { STAGE_BOOT = 1, STAGE_RUNTIME = 2, STAGE_PJIT = 3 };

/* What a stage records about the two slots of the stage after it, for the UART service's status line. */
typedef struct {
    slot_view_t view[2];
    char build[2][24]; /* the first characters of each slot's build text */
} slot_report_t;

typedef struct {
    uint32_t magic, version;
    uint32_t rstst;              /* PRM_RSTST as the bootloader found it (and then cleared) */
    volatile uint32_t stage;     /* the stage running now: each stage sets it */
    uint32_t rt_slot;            /* the runtime slot started (1, 2) */
    volatile uint32_t pjit_slot; /* the PJIT slot started (the runtime sets it) */
    slot_report_t rt, pjit;      /* (the runtime fills pjit) */
    char build[48];              /* the bootloader's version, date and commit */
    volatile unsigned window;    /* the window's virtual address in the running stage's mapping; 0 while the peripherals are at their physical addresses.
                                    A stage changes it with IRQs masked, in the same step as its mapping */
    volatile uint32_t irq_next;  /* the running stage's IRQ handler: every IRQ but the UART's goes there, as the exception left it (0: none) */
    volatile uint32_t request;   /* a frame for the running stage (FRAME_CMD: RN, EX, the settings' frames), 0 for none: the service sets it (the newest wins), the stage that acts on it clears it */
    frame_t frame;               /* the service's frame parser: the bytes it holds as a possible frame (an XMODEM receiver releases them, IRQs masked) */
    volatile uint32_t head, tail; /* the receive ring: what came over the UART that is not part of a frame. The service writes ring[head], a stage reads
                                    ring[tail] and then advances tail (both count bytes; the index is the count modulo HANDOFF_RING) */
    volatile uint8_t ring[HANDOFF_RING];
} handoff_t;

_Static_assert(offsetof(handoff_t, window) == HANDOFF_AT_WINDOW, "start.S reads handoff.window");
_Static_assert(offsetof(handoff_t, irq_next) == HANDOFF_AT_IRQ_NEXT, "start.S reads handoff.irq_next");

#endif
#endif
