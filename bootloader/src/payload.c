/*
 * payload.c -- PJIT, the payload the bootloader starts (platform/buffee, make bundle-<test>): an LZTB bundle read from the flash slot or received over XMODEM into DRAM
 * and unpacked to its link addresses at the top of the DDR (docs/buffee/BUFFEE_MAP.md; the image starts with its exception vectors at 0x9F600000, whose first word
 * branches to _start), then called like a function. It hands the CPU back when the Amiga is reset (it is started again after a recalibration) or on ESC x3.
 *
 * Copyright (c) 2020-2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include <string.h>
#include "cp15.h"
#include "main.h"
#include "lzt.h"
#include "store.h"
#include "gpak.h"
#include "busclock.h"
#include "amiga.h"
#include "payload.h"
#include "request.h"
#include "stage.h"

#define PJIT_SCRATCH  0x91000000u       /* the unpacker's scratch: the largest part (1 MB) + slack */
#define PJIT_IMAGE    0x9F600000u
#define PJIT_MAILBOX  ((volatile uint32_t*)0x9F5FFFF0u)  /* to the payload: 1 = this is a restart after an Amiga reset */

/* What the bootloader tells the payload (read by platform/buffee/buffee.c): the boot settings and whether the MapROM image is already in the DRAM. */
#define BOOTINFO ((volatile bootinfo_t*)0x9F5FFF00u)
#define BOOTINFO_MAGIC 0x544F4F42u      /* 'BOOT' */
#define MAPROM_STAGE   0x9FE00000u      /* the 1 MB behind guest $F00000-$FFFFFF (BUFFEE_MAPROM_PHYS); the image sits at its offset inside that megabyte */
typedef struct { uint32_t magic; uint16_t maprom_base_64k; uint8_t maprom_src, maprom_size_log2, ram_mode, boot_flags, rom_staged, pace; uint32_t rom_size; struct { uint16_t base_mb; uint8_t size_log2, flags; } region[4]; uint32_t bus_hz;
                 uint8_t pjit_slot, slot_state[2], req_version; uint32_t slot_seq[2]; uint32_t handoff; } bootinfo_t;
/* region[] at byte 16, bus_hz at 32; at 36 the PJIT slot that was started (0 backup, 1 update), each slot's state (SLOT_*) and the version of the request page (request.h)
   this runtime serves when the payload returns RET_REQUEST; at 40 the slots' sequence numbers; at 48 the staged boot's handoff (its physical address, 0: none) */

/* The payload's return codes besides 0: 0x100 the Amiga was reset; 0x110 + k a test asks for one Buffee-side piece to be set up again (bit 0 the PRU, bit 1 the
   GreenPAK image, bit 2 the GPMC; tests/buffee/buffee_reroll.c, buffee_bus.c), then a recalibration. Either way the payload is started again. */
#define RET_AMIGA_RESET 0x100
#define RET_REROLL      0x110
#define RET_REQUEST     0x120           /* the payload filled the request page (request.h): the runtime serves it and resets the board */
#define RET_RUN         0x130           /* the UART service's RN frame: a bundle over XMODEM is run once from RAM (PJITRunOnce) */

static int pjit_loaded;
static const uint32_t slot_off[2] = { SLOT_PJIT1_OFF, SLOT_PJIT2_OFF }, slot_max[2] = { SLOT_PJIT1_MAX, SLOT_PJIT2_MAX };
pjit_slots_t pjit_slots = { { SLOT_EMPTY, SLOT_EMPTY }, SLOT_NONE, { 0, 0 } };

/* Each PJIT slot's header (no CRC check): empty, good or marked bad, and its sequence number. A slot for another interface version reads as empty. */
void PJITScanSlots(void) {
    slot_hdr_t h;
    int k, rc;

    for (k = 0; k < 2; k++) {
        rc = StoreHeader(slot_off[k], slot_max[k], SLOT_MAGIC_PJIT, &h);
        if (rc != STORE_ABSENT && h.iface != RT_IFACE) rc = STORE_ABSENT;
        pjit_slots.state[k] = rc == STORE_OK ? SLOT_GOOD : rc == STORE_MARKED_BAD ? SLOT_BAD : SLOT_EMPTY;
        pjit_slots.seq[k] = rc == STORE_ABSENT ? 0 : h.seq;
    }
}

uint32_t PJITNextSeq(void) {
    PJITScanSlots();
    return (pjit_slots.seq[0] > pjit_slots.seq[1] ? pjit_slots.seq[0] : pjit_slots.seq[1]) + 1;
}

int PJITStore(int slot, const void* src, uint32_t len, uint32_t iface, const char* build) {
    uint32_t seq;

    if (len < 8 || *(const uint32_t*)src != 0x42545A4Cu) { printf("That is not a PJIT bundle (no LZTB header)\n"); return REQ_E_FORMAT; }
    seq = PJITNextSeq();
    printf("PJIT: into slot %d as #%lu\n", slot + 1, (unsigned long)seq);
    return StoreWrite(slot_off[slot], slot_max[slot], SLOT_MAGIC_PJIT, src, len, seq, iface ? iface : RT_IFACE, build);
}

void PJITEraseSlot(int slot) { StoreErase(slot_off[slot]); }

static uint32_t rom_preloaded;          /* the size of a flash ROM image PreloadROM put in place for the next StageROM, 0 for none */
static int rom_fallback;                /* MapROM from the flash with no image there: this boot runs the Amiga's own ROM (nothing on the board could fix it) */

/* The flash's ROM image into its place in the staging megabyte (the rest reads 0xFF, as an empty bus does): its size, 0 when it is damaged or missing. */
static uint32_t LoadFlashROM(void) {
    uint32_t base = (uint32_t)settings.maprom_base_64k << 16, size = 1u << settings.maprom_size_log2, *sect = (uint32_t*)MAPROM_STAGE, i, n = 0;
    double t0 = ReadDMTimerSeconds();
    int rc;

    if ((base & 0xFFFFFu) + size > 0x100000u || size < 0x10000u) { printf("MapROM: base %06lX size %lu KB does not fit one megabyte\n", (unsigned long)base, (unsigned long)(size >> 10)); return 0; }
    for (i = 0; i < 0x100000u / 4; i++) sect[i] = 0xFFFFFFFFu;
    rc = StoreLoad(SLOT_ROM_OFF, SLOT_ROM_MAX, SLOT_MAGIC_ROM, (uint8_t*)(MAPROM_STAGE + (base & 0xFFFFFu)), &n, 0);
    if (rc) { printf("MapROM: the ROM image in the flash is %s\n", rc == STORE_BAD_CRC ? "damaged (CRC)" : "not there"); return 0; }
    info("MapROM: %lu bytes from the flash at %06lX in %0.3f s\n", (unsigned long)n, (unsigned long)base, ReadDMTimerSeconds() - t0);
    return n;
}

/* The flash's ROM image, once per boot; none there: this boot runs the Amiga's own ROM. */
static void FlashROMOnce(void) {
    if (settings.maprom_src != MAPROM_FLASH || rom_preloaded || rom_fallback) return;
    rom_preloaded = LoadFlashROM();
    if (!rom_preloaded) {
        rom_fallback = 1;
        printf("MapROM: this boot runs the Amiga's own ROM (`buffee COPYROM` stores one in the flash)\n");
    }
}

int PreloadROM(void) {
    FlashROMOnce();
    return 0;
}

int StageROM(void) {
    config_t *c = &settings;
    int src;
    FlashROMOnce();
    src = rom_fallback ? MAPROM_OFF : c->maprom_src;
    bootinfo_t bi = { BOOTINFO_MAGIC, c->maprom_base_64k, (uint8_t)src, c->maprom_size_log2, c->ram_mode,
                      (c->boot_flags & ~BOOT_FASTOFF) | BOOT_24BIT | (amiga_lanes == LANES_STRAIGHT ? BOOT_NOSWAP : 0) | (console_verbose ? BOOT_VERBOSE : 0) |
                      (pjit_slots.booted == SLOT_NONE ? BOOT_RAMRUN : 0), 0, c->pace, 0 };
    uint32_t base = (uint32_t)c->maprom_base_64k << 16, size = 1u << c->maprom_size_log2;
    uint32_t *sect = (uint32_t*)MAPROM_STAGE, i;
    double t0;
    int k;

    bi.bus_hz = (uint32_t)(boot.bus_mhz * 1e6 + 0.5);
    bi.pjit_slot = pjit_slots.booted; bi.slot_state[0] = pjit_slots.state[0]; bi.slot_state[1] = pjit_slots.state[1]; bi.req_version = REQ_VERSION;
    bi.slot_seq[0] = pjit_slots.seq[0]; bi.slot_seq[1] = pjit_slots.seq[1];
    bi.handoff = (uint32_t)stage_ho;
    for (k = 0; k < 4 && !(c->boot_flags & BOOT_FASTOFF); k++) {                  /* (fast RAM off: none, bi's regions stay zero) */
        bi.region[k].base_mb = c->mem_region[k].base_mb; bi.region[k].size_log2 = c->mem_region[k].size_log2; bi.region[k].flags = c->mem_region[k].flags;
    }
    if (src == MAPROM_FLASH) {
        bi.rom_size = rom_preloaded;
        rom_preloaded = 0;
        bi.rom_staged = 1;
    } else if (src != MAPROM_OFF) {
        if ((base & 0xFFFFFu) + size > 0x100000u || size < 0x10000u) { printf("MapROM: base %06lX size %lu KB does not fit one megabyte\n", (unsigned long)base, (unsigned long)(size >> 10)); return -1; }
        t0 = ReadDMTimerSeconds();
        for (i = 0; i < 0x100000u / 4; i++) sect[i] = 0xFFFFFFFFu;                       /* an empty bus reads 0xFF */
        if (AmigaCopyROM((uint8_t*)(MAPROM_STAGE + (base & 0xFFFFFu)), base, size)) return -1;
        bi.rom_size = size;
        info("MapROM: %lu KB copied from the Amiga's ROM at %06lX in %0.3f s\n", (unsigned long)(size >> 10), (unsigned long)base, ReadDMTimerSeconds() - t0);
        bi.rom_staged = 1;
    }
    CP15DCacheCleanFlush();
    *BOOTINFO = bi;
    CP15DCacheCleanFlush();
    return 0;
}

static int Unpack(uint32_t n) {
    double t0;
    int rc;

    lzt_neon_enable();
    t0 = ReadDMTimerSeconds();
    rc = lztb_load((const uint8_t*)RX_BUF, (uint8_t*)0, (uint8_t*)PJIT_SCRATCH);
    CP15DCacheCleanFlush();
    CP15ICacheFlush();
    if (rc) printf("PJIT: the bundle (%lu bytes) does not unpack (rc %d)\n", (unsigned long)n, rc);
    else info("PJIT: unpacked %lu bytes in %0.3f s\n", (unsigned long)n, ReadDMTimerSeconds() - t0);
    pjit_loaded = (rc == 0);
    return rc;
}

/* What the runtime found, for the UART service's status line (the handoff). */
static void Report(const slot_hdr_t* h, const slot_view_t* v) {
    int k;
    unsigned i;

    if (!stage_ho) return;
    for (k = 0; k < 2; k++) {
        stage_ho->pjit.view[k] = v[k];
        for (i = 0; i + 1 < sizeof stage_ho->pjit.build[k]; i++) stage_ho->pjit.build[k][i] = h[k].build[i];
        stage_ho->pjit.build[k][i] = 0;
    }
    stage_ho->pjit_slot = pjit_slots.booted == SLOT_NONE ? 0 : pjit_slots.booted + 1u;
}

/* The staged boot's choice (miniboot/slot.c, docs/buffee/BOOT_STAGES.md): slot 2 while it is valid, not bad, and good or with a try left; then slot 1; then
   slot 2 whatever its state. A slot is read in full (its CRC) and unpacked only when it is chosen; one that fails is passed over, and slot 2 is marked bad
   for it (slot 1 is never marked). Before a slot that has not proved itself is started, one of its try bytes is programmed; PJIT marks it good. */
int PJITLoad(void) {
    slot_hdr_t h[2];
    slot_view_t v[2];
    slot_choice_t c;
    uint32_t n = 0;
    int k, rc;

    pjit_loaded = 0;
    pjit_slots.booted = SLOT_NONE;
    PJITScanSlots();
    for (k = 0; k < 2; k++) {
        rc = StoreHeader(slot_off[k], slot_max[k], SLOT_MAGIC_PJIT, &h[k]);
        slot_state(&h[k], &v[k]);
        v[k].valid = rc != STORE_ABSENT && h[k].iface == RT_IFACE;
        if (!v[k].valid) h[k].build[0] = 0;
    }
    for (;;) {
        c = slot_choose(&v[0], &v[1]);
        if (c.bad2 && !v[1].bad) {
            StoreMarkBad(slot_off[1]);
            v[1].bad = 1;
            pjit_slots.state[1] = SLOT_BAD;
            printf("PJIT 2: bad\n");
        }
        if (!c.slot) break;
        k = c.slot - 1;
        rc = StoreLoad(slot_off[k], slot_max[k], SLOT_MAGIC_PJIT, (void*)RX_BUF, &n, 0);
        if (rc == STORE_OK && Unpack(n) == 0) {
            if (c.try_at >= 0) {
                StoreProgram(slot_off[k], SLOT_AT_TRIES + (uint32_t)c.try_at);
                v[k].tries++;
            }
            pjit_slots.booted = k;
            printf("PJIT %d: #%lu %s\n", k + 1, (unsigned long)pjit_slots.seq[k], h[k].build);
            Report(h, v);
            return 0;
        }
        printf("PJIT %d: %s\n", k + 1, rc == STORE_BAD_CRC ? "damaged (CRC)" : rc == STORE_OK ? "does not unpack" : "not readable");
        v[k].valid = 0;
        if (k == 1) {
            StoreMarkBad(slot_off[1]);
            pjit_slots.state[1] = SLOT_BAD;
        }
    }
    Report(h, v);
    printf("PJIT: none in the flash\n");
    return -1;
}

/* No PJIT in the flash: a slot image of PJIT slot 1 over XMODEM-1K (the header page as the build writes it, then the bundle) for about 25 s, stored, then a
   reset of the board either way. */
void PJITFromXMODEM(void) {
    const slot_hdr_t* h = (const slot_hdr_t*)RX_BUF;
    const uint8_t* data = (const uint8_t*)RX_BUF + SLOT_HDR;
    uint32_t n;
    int rc = -1;

    printf("no PJIT: waiting for slot 1 over XMODEM-1K\n");
    n = LoadXMODEM(RX_BUF);
    if (n > SLOT_HDR && h->magic == SLOT_MAGIC_PJIT && h->len <= n - SLOT_HDR && ~crc32_update(0xFFFFFFFFu, data, h->len) == h->crc)
        rc = PJITStore(0, data, h->len, h->iface, h->build);
    else if (n) printf("That is not a PJIT slot image\n");
    printf(rc ? "PJIT 1 not written\n" : "PJIT 1 written\n");
    UART0Flush();
    Reset();
}

int PJITFromMemory(const void* src, uint32_t len) {
    if (len > PJIT_SCRATCH - RX_BUF) return REQ_E_RANGE;
    memmove((void*)RX_BUF, src, len);
    pjit_slots.booted = SLOT_NONE;
    return Unpack(len) ? REQ_E_FORMAT : 0;
}

/* The UART service's RN frame (docs/buffee/BOOT_STAGES.md): a PJIT bundle over XMODEM-1K, as built (.lzt) or as a slot image, run from RAM behind a clean Amiga
   reset and nothing stored. An Amiga reset runs it again; anything else, or no bundle, ends in a reset of the board, which boots the flash's PJIT. */
void PJITRunOnce(void) {
    const slot_hdr_t* h = (const slot_hdr_t*)RX_BUF;
    const uint8_t* p = (const uint8_t*)RX_BUF;
    uint32_t n;

    if (stage_ho) stage_ho->request = 0;
    printf("RN: waiting for a bundle over XMODEM-1K\n");
    n = LoadXMODEM(RX_BUF);
    if (n > SLOT_HDR && h->magic == SLOT_MAGIC_PJIT && h->len <= n - SLOT_HDR) { p += SLOT_HDR; n = h->len; }
    if (n >= 8 && *(const uint32_t*)p == 0x42545A4Cu && PJITFromMemory(p, n) == 0 && StageROM() == 0) {
        printf("Starting PJIT from RAM\n");
        PJITRun(1);
    } else printf("No bundle to run\n");
    printf("Resetting the board\n");
    UART0Flush();
    Reset();
}

void PJITRun(int clean_reset) {
    volatile request_t* r = (volatile request_t*)REQ_PAGE;
    int ret, k;

again:
    if (!pjit_loaded) { printf("PJIT is not loaded\n"); return; }
    *PJIT_MAILBOX = 0;
    if (clean_reset) {                                      /* the machine starts clean: Agnus, Paula, the CIAs and the overlay (it is on after a reset) */
        AssertReset(); WaitMSDMTimer(100); ReleaseReset();
        WaitResetReleased(100);
        ASNCalibrate();
    }
    while ((ret = ((int(*)(void))PJIT_IMAGE)()) == RET_AMIGA_RESET || (ret & ~0xF) == RET_REROLL) {
        if (stage_ho) stage_ho->stage = STAGE_RUNTIME;      /* (PJIT put the IRQ path and the window back as they were) */
        if (ret == RET_AMIGA_RESET) {                       /* wait for the host to let RESET go, then recalibrate: the colour clock may have re-phased */
            WaitResetReleased(RESET_SETTLE_MS);
            info("\nAmiga reset: recalibrating\n");
        } else {
            k = ret & 0xF;
            if (k & 1) RestartPRU();
            if (k & 2) GPReloadImage();
            if (k & 4) InitGPMC((float)boot.bus_mhz);
            printf("\nre-roll %d\n", k);
        }
        ASNCalibrate();
        *PJIT_MAILBOX = 1;
    }
    printf("PJIT returned %d\n", ret);
    if (ret == RET_RUN) PJITRunOnce();
    if (ret != RET_REQUEST) return;
    ret = ServeRequest(r, REQ_FROM_PAYLOAD);                /* a request from the Amiga */
    if (r->cmd == REQ_RUN_PJIT && ret == 0 && StageROM() == 0) { clean_reset = 1; goto again; }      /* a bundle to try: it runs from a clean Amiga reset */
    printf("Request %s (%d): resetting the board\n", ret ? "failed" : "done", ret);                  /* anything else ends with a start from the flash */
    UART0Flush();
    Reset();
}
