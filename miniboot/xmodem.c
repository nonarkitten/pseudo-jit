/*
 * xmodem.c -- XMODEM-1K (CRC) into a slot, straight to the flash. The sender sends a slot image as the build writes it: the 256-byte header page, then the
 * data. The data is written as it comes; at the end it is read back from the flash and checked against the header's CRC, and only then is the header written
 * (in one page program), so an interrupted or bad transfer leaves an empty slot.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "xmodem.h"
#include "hw.h"
#include "slot.h"

#define SOH 0x01
#define STX 0x02
#define EOT 0x04
#define ACK 0x06
#define NAK 0x15
#define CAN 0x18

extern int ring_getc(void);
extern void ring_release(void);

static uint8_t blk[1024];

static int getc_ms(uint32_t ms) {
    uint32_t t0 = ticks();
    int released = 0;
    do {
        int c = ring_getc();
        if (c >= 0) return c;
        if (!released && ms_since(t0) >= 10) { /* quiet for 10 ms: what the frame parser holds is data (frame.h) */
            ring_release();
            released = 1;
        }
        wdt_feed();
    } while (ms_since(t0) < ms);
    return -1;
}

static uint16_t crc16(const uint8_t *p, uint32_t n) {
    uint16_t c = 0;
    while (n--) {
        c ^= (uint16_t)(*p++ << 8);
        for (int k = 0; k < 8; k++) c = c & 0x8000 ? (uint16_t)(c << 1 ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

/* the data read back from the flash: its CRC-32 */
static uint32_t flash_crc(uint32_t addr, uint32_t len) {
    uint32_t crc = ~0u;
    while (len) {
        uint32_t n = len < sizeof blk ? len : sizeof blk;
        flash_read(addr, blk, n);
        crc = slot_crc(crc, blk, n);
        addr += n, len -= n;
        wdt_feed();
    }
    return ~crc;
}

int xmodem_slot(uint32_t off, uint32_t max, uint32_t magic, uint32_t wait_ms) {
    static slot_hdr_t hdr;
    static uint8_t page[SLOT_HDR];
    uint32_t got = 0, erased = off, t0 = ticks();
    uint8_t want = 1;
    int c, started = 0;

    for (;;) {
        if (!started) { /* 'C' asks for XMODEM-CRC; once a second until a block comes or the wait is over */
            if (ms_since(t0) >= wait_ms) return XM_TIMEOUT;
            uart_putc('C');
            c = getc_ms(1000);
            if (c < 0) continue;
        } else if ((c = getc_ms(10000)) < 0)
            return XM_FAILED;
        if (c == EOT) {
            uart_putc(ACK);
            break;
        }
        if (c == CAN) return XM_FAILED;
        if (c != SOH && c != STX) continue;
        uint32_t n = c == STX ? 1024 : 128, i;
        int b1 = getc_ms(1000), b2 = getc_ms(1000);
        for (i = 0; i < n; i++) {
            if ((c = getc_ms(1000)) < 0) break;
            blk[i] = (uint8_t)c;
        }
        int h = getc_ms(1000), l = getc_ms(1000);
        if (i < n || b1 < 0 || b2 < 0 || h < 0 || l < 0 || (b1 ^ b2) != 0xFF || crc16(blk, n) != (uint16_t)(h << 8 | l)) {
            uart_putc(NAK);
            continue;
        }
        started = 1;
        if ((uint8_t)b1 == (uint8_t)(want - 1)) { /* a repeat of the last block: our ACK was lost */
            uart_putc(ACK);
            continue;
        }
        if ((uint8_t)b1 != want) {
            uart_putc(CAN), uart_putc(CAN);
            return XM_FAILED;
        }
        want++;
        for (i = 0; i < n; i++, got++) { /* the header page first, kept here; the data to the flash */
            if (got < SLOT_HDR) {
                page[got] = blk[i];
                continue;
            }
            uint32_t a = off + got;
            if (got - SLOT_HDR >= max - SLOT_HDR) {
                uart_putc(CAN), uart_putc(CAN);
                return XM_TOO_BIG;
            }
            if (a >= erased) {
                flash_erase4k(a); /* the first sector holds the header page: the old image is gone with it */
                erased = (a & ~0xFFFu) + 0x1000;
            }
        }
        /* write what of this block is data (the page programs may straddle blocks: write per block, page by page) */
        uint32_t first = got - n; /* the stream offset of blk[0] */
        uint32_t s = first < SLOT_HDR ? SLOT_HDR - first : 0;
        if (s < n) flash_write(off + first + s, blk + s, n - s);
        uart_putc(ACK);
    }

    for (uint32_t i = 0; i < sizeof hdr; i++) ((uint8_t *)&hdr)[i] = page[i];
    if (got < SLOT_HDR || hdr.magic != magic || hdr.len > got - SLOT_HDR || hdr.len > max - SLOT_HDR) return XM_BAD_IMAGE;
    if (flash_crc(off + SLOT_HDR, hdr.len) != hdr.crc) return XM_BAD_IMAGE;
    for (uint32_t i = sizeof hdr; i < SLOT_HDR; i++) page[i] = 0xFF;
    page[SLOT_AT_BAD] = page[SLOT_AT_GOOD] = 0xFF;
    for (uint32_t i = 0; i < SLOT_TRIES; i++) page[SLOT_AT_TRIES + i] = 0xFF;
    flash_program(off, page, SLOT_HDR); /* the header last */
    return XM_OK;
}
