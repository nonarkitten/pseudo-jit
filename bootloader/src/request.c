/*
 * request.c -- serving the request page (request.h): the JTAG installer's commands while the runtime waits for them, and the one request a payload returns with.
 * Every request with data is checked before the flash is touched: the data lies in the DRAM's free pool, has the CRC the request gives and looks like what it claims.
 *
 * Copyright (c) 2026 the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "cp15.h"
#include "main.h"
#include "store.h"
#include "payload.h"
#include "request.h"
#include "amiga.h"
#include "stage.h"

#define POOL_START 0x80000000u          /* the guest's pool (docs/buffee/BUFFEE_MAP.md): free while the runtime runs */
#define POOL_END   0x9F000000u
#define BUF_MAX    0x01000000u          /* RX_BUF up to the unpacker's scratch */

static const char* const cmd_name[] = { "none", "store PJIT", "store a ROM image", "store the bootloader", "copy the Amiga's ROM", "settings", "erase the update",
                                        "reboot", "status", "run a PJIT bundle", "wipe the flash and the EEPROM", "store a runtime", "store PJIT in slot 2" };

/* One slot's state for the status. */
static void SlotStatus(const char* name, uint32_t off, uint32_t max, uint32_t magic) {
    slot_hdr_t h;
    slot_view_t v;
    uint32_t n = 0, seq = 0;
    int rc = StoreHeader(off, max, magic, &h);

    slot_state(&h, &v);
    if (rc == STORE_OK || rc == STORE_MARKED_BAD) rc = StoreLoad(off, max, magic, 0, &n, &seq) == STORE_BAD_CRC ? STORE_BAD_CRC : rc;
    if (magic == SLOT_MAGIC_ROM) {                      /* (no trial for a ROM image) */
        printf("  %-9s %s", name, rc == STORE_ABSENT ? "empty" : rc == STORE_BAD_CRC ? "damaged (CRC)" : "stored");
        if (rc != STORE_ABSENT) printf(", %lu bytes", (unsigned long)h.len);
        printf("\n");
        return;
    }
    printf("  %-9s %s", name, rc == STORE_ABSENT ? "empty" : rc == STORE_BAD_CRC ? "damaged (CRC)" : v.bad ? "bad" : v.good ? "good" : "untested");
    if (rc != STORE_ABSENT) printf(", %lu bytes, #%lu, tries %u, interface %lu, %.63s", (unsigned long)h.len, (unsigned long)h.seq, v.tries, (unsigned long)h.iface,
                                   h.build[0] == (char)0xFF ? "" : h.build);
    printf("\n");
}

static void FlashStatus(void) {
    SlotStatus("runtime 1", SLOT_RT1_OFF, SLOT_RT_MAX, SLOT_MAGIC_RT);
    SlotStatus("runtime 2", SLOT_RT2_OFF, SLOT_RT_MAX, SLOT_MAGIC_RT);
    SlotStatus("PJIT 1", SLOT_PJIT1_OFF, SLOT_PJIT1_MAX, SLOT_MAGIC_PJIT);
    SlotStatus("PJIT 2", SLOT_PJIT2_OFF, SLOT_PJIT2_MAX, SLOT_MAGIC_PJIT);
    SlotStatus("ROM", SLOT_ROM_OFF, SLOT_ROM_MAX, SLOT_MAGIC_ROM);
}

/* The Amiga's own ROM (the MapROM address and size of the settings) read through the bus, as an image for the ROM slot. */
static int StoreAmigaROM(void) {
    uint32_t base = (uint32_t)settings.maprom_base_64k << 16, size = 1u << settings.maprom_size_log2;

    printf("Reading %lu KB at %06lX\n", (unsigned long)(size >> 10), (unsigned long)base);
    if (AmigaCopyROM((void*)RX_BUF, base, size)) { printf("Nothing stored\n"); return -1; }
    return StoreWrite(SLOT_ROM_OFF, SLOT_ROM_MAX, SLOT_MAGIC_ROM, (void*)RX_BUF, size, 0, 0, 0);
}

static int DataOK(uint32_t addr, uint32_t len, uint32_t crc, uint32_t max) {
    if (len == 0 || len > max || addr < POOL_START || addr >= POOL_END || len > POOL_END - addr) { printf("Request: %lu bytes at %08lX: not in the free DRAM, or too big\n",
                                                                                                  (unsigned long)len, (unsigned long)addr); return REQ_E_RANGE; }
    if (~crc32_update(0xFFFFFFFFu, (const void*)addr, len) != crc) { printf("Request: the data does not have CRC %08lX\n", (unsigned long)crc); return REQ_E_CRC; }
    return 0;
}

int ServeRequest(volatile request_t* r, int from) {
    uint32_t cmd = r->cmd, addr = r->addr, len = r->len, crc = r->crc;
    char text[sizeof r->text];
    int rc, i;

    if (r->magic != REQ_MAGIC) { printf("Request: no request page\n"); return REQ_E_COMMAND; }
    if (cmd >= sizeof cmd_name / sizeof cmd_name[0] ||
        (from == REQ_FROM_PAYLOAD && (cmd == REQ_STORE_BOOT || cmd == REQ_REBOOT || cmd == REQ_WIPE || cmd == REQ_STORE_RUNTIME || cmd == REQ_STORE_PJIT2)) ||
        (from == REQ_FROM_JTAG && cmd == REQ_RUN_PJIT)) {
        printf("Request %lu: not served here\n", (unsigned long)cmd);
        return REQ_E_COMMAND;
    }
    printf("Request: %s\n", cmd_name[cmd]);
    switch (cmd) {
    case REQ_STORE_PJIT:
    case REQ_STORE_PJIT2: {
        int k = from == REQ_FROM_PAYLOAD || cmd == REQ_STORE_PJIT2;
        if ((rc = DataOK(addr, len, crc, (k ? SLOT_PJIT2_MAX : SLOT_PJIT1_MAX) - SLOT_HDR))) return rc;
        for (i = 0; i < (int)sizeof text - 1 && r->text[i]; i++) text[i] = r->text[i];
        text[i] = 0;
        return PJITStore(k, (const void*)addr, len, r->iface, text);
    }
    case REQ_STORE_ROM:
        if ((rc = DataOK(addr, len, crc, SLOT_ROM_MAX - SLOT_HDR))) return rc;
        if (len < 0x10000u || (len & (len - 1))) { printf("A ROM image is 64 KB to 1 MB, a power of two\n"); return REQ_E_FORMAT; }
        return StoreWrite(SLOT_ROM_OFF, SLOT_ROM_MAX, SLOT_MAGIC_ROM, (const void*)addr, len, 0, 0, 0);
    case REQ_STORE_RUNTIME: {
        const slot_hdr_t* h = (const slot_hdr_t*)addr;
        if ((rc = DataOK(addr, len, crc, SLOT_RT_MAX))) return rc;
        if (len <= SLOT_HDR || h->magic != SLOT_MAGIC_RT || h->len > len - SLOT_HDR || ~crc32_update(0xFFFFFFFFu, (const uint8_t*)addr + SLOT_HDR, h->len) != h->crc) {
            printf("That is not a runtime slot image\n");
            return REQ_E_FORMAT;
        }
        return StoreWrite(SLOT_RT1_OFF, SLOT_RT_MAX, SLOT_MAGIC_RT, (const uint8_t*)addr + SLOT_HDR, h->len, h->seq, h->iface, h->build);
    }
    case REQ_STORE_BOOT:
        if ((rc = DataOK(addr, len, crc, BUF_MAX))) return rc;
        if (BootloaderInFlash((const void*)addr, len)) { printf("The flash holds this bootloader already: left alone\n"); return 0; }
        return UpdateBootloader((const void*)addr, len) ? REQ_E_FORMAT : 0;
    case REQ_COPY_ROM:
        if (!boot.bus) { printf("The Amiga's bus is not running\n"); return REQ_E_BUS; }
        return StoreAmigaROM();
    case REQ_SETTINGS:
        for (i = 0; i < (int)sizeof text - 1 && r->text[i]; i++) text[i] = r->text[i];
        text[i] = 0;
        if (SettingsApply(text) < 0) return REQ_E_SETTING;
        return SaveConfigTrial() ? REQ_E_SETTING : 0;   /* on trial, as a save from the Amiga (docs/buffee/BOOT_STAGES.md) */
    case REQ_ERASE_UPDATE:
        PJITEraseSlot(1);
        printf("PJIT slot 2 is empty: slot 1 boots\n");
        return 0;
    case REQ_REBOOT:
        UART0Flush();
        Reset();
        return 0;
    case REQ_STATUS:
        FlashStatus();
        SettingsShow();
        return 0;
    case REQ_RUN_PJIT:
        if ((rc = DataOK(addr, len, crc, BUF_MAX))) return rc;
        return PJITFromMemory((const void*)addr, len);
    case REQ_WIPE:
        rc = StoreWipe((void*)RX_BUF, 0x10000u);
        if (WipeEEPROM()) rc = REQ_E_WIPE;
        if (rc) return REQ_E_WIPE;
        printf("The flash and the EEPROM are blank: the board starts only from a debugger or the UART until it is installed again\n");
        return 0;
    default:
        return 0;
    }
}

/* The debugger writes the page and the data with the CPU halted, possibly past the caches (through the system bus): the data cache is off while this runs. */
void JTAGService(void) {
    volatile request_t* r = (volatile request_t*)REQ_PAGE;
    uint32_t seq;
    int i;

    CP15DCacheCleanFlush();
    CP15DCacheDisable();
    for (i = 0; i < (int)(sizeof *r / 4); i++) ((volatile uint32_t*)r)[i] = 0;
    r->buf = RX_BUF;
    r->buf_max = BUF_MAX;
    r->log = (uint32_t)&console_log;
    r->version = REQ_VERSION;
    r->magic = REQ_MAGIC;
    printf("JTAG: waiting for requests\n");
    for (;;) {
        r->state = REQ_READY;
        while ((seq = r->seq) == r->done) ;
        r->state = REQ_BUSY;
        r->result = ServeRequest(r, REQ_FROM_JTAG);
        printf("JTAG: request %lu %s (%ld)\n", (unsigned long)seq, r->result ? "failed" : "done", (long)r->result);
        r->done = seq;
    }
}
