/*
 * stage.h -- the runtime's place in the staged boot (docs/buffee/BOOT_STAGES.md): what the bootloader handed it, the watchdog, the runtime's own slot.
 *
 * Copyright (c) 2026 the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#ifndef STAGE_H
#define STAGE_H
#include <stdint.h>
#include "handoff.h"

#define RT_IFACE 1u                     /* the interface version this runtime serves (a PJIT slot names the one it needs) */

extern handoff_t *stage_ho;             /* the bootloader's handoff, or 0 when a debugger started the runtime */

void StageStart(void);                  /* first thing in main: the handoff, the IRQ path through the bootloader, the watchdog */
void WatchdogFeed(void);                /* reloads the bootloader's watchdog (1.5 s); nothing when a debugger started the runtime */
void StageGood(void);                   /* marks the runtime slot that is running as good, once */
int  StageGetc(void);                   /* the next byte from the bootloader's ring, or -1 */
void StageRelease(void);
void StageFrame(void);                  /* a frame the UART service left for the runtime, but RN and EX (the caller's): a settings' frame applied and answered
                                           (settings_set.c), any other answered ?? */
void StageNote(void);                   /* one line: why the board reset, the bootloader's build, the runtime slots' states (for the log a user reads from the Amiga) */                /* the bytes the UART service holds as a possible frame, into the ring (an XMODEM receiver whose line went quiet) */

#endif
