/*
 * main.c -- the bootloader (docs/buffee/BOOT_STAGES.md): the watchdog, the UART service, the choice of a runtime slot, its load into the on-chip RAM, and the
 * jump to it. When neither slot holds a good runtime it waits 30 s for one over XMODEM-1K into slot 1, then resets and waits again. Started by the ROM's UART
 * boot on a board whose flash holds no bootloader, it first writes itself there. It knows nothing of PJIT or the Amiga.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "handoff.h"
#include "hw.h"
#include "regs.h"
#include "slot.h"
#include "xmodem.h"

#ifndef BUILD_TEXT
#define BUILD_TEXT "dev"
#endif

#define RT_LOAD 0x402F0400u /* the runtime's place: up to the bootloader at 0x4030C000 */
#define RT_ROOM 0x1BC00u
#define BOOT_LOAD 0x402F0400u /* where the ROM puts the image it boots */

extern char _start[], __image_end[];

extern void service_start(void);

handoff_t handoff;

static const uint32_t rt_off[2] = {SLOT_RT1_OFF, SLOT_RT2_OFF};

/* Reads slot n's header into h and, when it is a runtime that fits, its data into the runtime's place; valid when the CRC matches. */
static void check(int n, slot_hdr_t *h, slot_view_t *v) {
    uint32_t off = rt_off[n], crc = ~0u;

    flash_read(off, h, sizeof *h);
    slot_state(h, v);
    v->valid = 0;
    if (h->magic != SLOT_MAGIC_RT || h->len == 0 || h->len > RT_ROOM || h->len > SLOT_RT_MAX - SLOT_HDR) return;
    for (uint32_t done = 0; done < h->len; done += 4096) {
        uint32_t k = h->len - done < 4096 ? h->len - done : 4096;
        flash_read(off + SLOT_HDR + done, (uint8_t *)RT_LOAD + done, k);
        crc = slot_crc(crc, (uint8_t *)RT_LOAD + done, k);
        wdt_feed();
    }
    v->valid = ~crc == h->crc;
}

static void note(int n, const slot_hdr_t *h, const slot_view_t *v) {
    handoff.rt.view[n] = *v;
    for (unsigned i = 0; i + 1 < sizeof handoff.rt.build[n]; i++) handoff.rt.build[n][i] = h->build[i];
}

/* The flash's boot header, as the ROM reads it: the image's length and its load address, then the image, in 32-bit words with the most significant byte first.
   No valid header means the ROM started this copy over its UART boot: it writes itself to the flash, the page that holds the header last, so a write cut short
   leaves no header and the ROM's UART boot comes up again. */
static void self_install(void) {
    static uint8_t page[256];
    uint32_t w[2], len = (uint32_t)(__image_end - _start), end = 8 + len, ok = 1;

    flash_read(SLOT_BOOT_OFF, w, sizeof w);
    if (__builtin_bswap32(w[1]) == BOOT_LOAD && __builtin_bswap32(w[0]) >= 8 && __builtin_bswap32(w[0]) <= SLOT_BOOT_MAX - 8) return;
    uart_puts("no bootloader in the flash: writing this one\n");
    flash_erase(SLOT_BOOT_OFF, end);
    for (uint32_t k = 1; k <= (end + 255) / 256; k++) { /* pages 1, 2, ..., then page 0 */
        uint32_t off = k == (end + 255) / 256 ? 0 : k * 256;
        for (uint32_t i = 0; i < 256; i += 4) {
            uint32_t pos = off + i, v = pos == 0 ? len : pos == 4 ? BOOT_LOAD : pos < end ? *(const uint32_t *)(_start + pos - 8) : 0xFFFFFFFFu;
            if (pos < end) v = __builtin_bswap32(v);
            page[i] = (uint8_t)v, page[i + 1] = (uint8_t)(v >> 8), page[i + 2] = (uint8_t)(v >> 16), page[i + 3] = (uint8_t)(v >> 24);
        }
        flash_program(off, page, 256);
        wdt_feed();
    }
    for (uint32_t off = 8; off < end; off += 4) { /* read back */
        flash_read(off, w, 4);
        ok &= __builtin_bswap32(w[0]) == *(const uint32_t *)(_start + off - 8);
    }
    uart_puts(ok ? "bootloader written\n" : "bootloader NOT written: the flash reads back differently\n");
}

static void program(uint32_t off, uint32_t at) {
    uint8_t z = 0;
    flash_program(off + at, &z, 1);
}

int main(void) {
    static slot_hdr_t h[2];
    slot_view_t v[2] = {{0}, {0}};
    int loaded;

    gp_supply_on();
    wdt_start();
    timer_start();
    uart_init();
    spi_init();
    handoff.magic = HANDOFF_MAGIC;
    handoff.version = HANDOFF_VERSION;
    handoff.rstst = PRM_RSTST;
    PRM_RSTST = handoff.rstst; /* (write 1 to clear) */
    handoff.stage = STAGE_BOOT;
    for (unsigned i = 0; i + 1 < sizeof handoff.build && BUILD_TEXT[i]; i++) handoff.build[i] = BUILD_TEXT[i];
    service_start();
    uart_printf("\nBuffee boot %s\n", BUILD_TEXT);
    self_install();

    /* slot 2 first; slot 1 is read only when slot 2 will not do (each check loads the image) */
    check(1, &h[1], &v[1]);
    loaded = 2;
    note(1, &h[1], &v[1]);
    if (!(v[1].valid && !v[1].bad && (v[1].good || v[1].tries < SLOT_TRIES))) {
        check(0, &h[0], &v[0]);
        loaded = 1;
    } else { /* slot 2 will do: slot 1's header only, for the status line (its CRC not checked) */
        flash_read(SLOT_RT1_OFF, &h[0], sizeof h[0]);
        slot_state(&h[0], &v[0]);
        v[0].valid = h[0].magic == SLOT_MAGIC_RT;
    }
    note(0, &h[0], &v[0]);
    slot_choice_t c = slot_choose(&v[0], &v[1]);
    if (c.bad2) {
        program(SLOT_RT2_OFF, SLOT_AT_BAD);
        uart_puts("runtime 2: bad\n");
    }
    if (c.slot == 0) {
        uart_puts("no runtime: waiting for slot 1 over XMODEM-1K\n");
        int r = xmodem_slot(SLOT_RT1_OFF, SLOT_RT_MAX, SLOT_MAGIC_RT, 30000);
        uart_printf(r == XM_OK ? "runtime 1 written\n" : "runtime 1 not written (%u)\n", (uint32_t)r);
        board_reset();
    }
    if (c.slot != loaded) check(c.slot - 1, &h[c.slot - 1], &v[c.slot - 1]);
    if (c.try_at >= 0) {
        program(rt_off[c.slot - 1], SLOT_AT_TRIES + (uint32_t)c.try_at);
        handoff.rt.view[c.slot - 1].tries++;
    }
    if (c.bad2) handoff.rt.view[1].bad = 1;
    if (c.slot == 1 && v[1].valid) uart_puts("runtime 2: not used, runtime 1\n");
    handoff.rt_slot = (uint32_t)c.slot;
    wdt_feed();
    ((void (*)(handoff_t *))RT_LOAD)(&handoff); /* with the MMU off, IRQs on: the vectors stay the bootloader's until the runtime sets its own */
    board_reset();
}
