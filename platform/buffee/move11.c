/* move11.c -- the move from 1.1 to the staged boot (docs/buffee/BOOT_STAGES.md, "Moving a 1.1 board over"), in the Kickstart bundle only.
 *
 * A 1.1 board takes this bundle like any update (the `buffee` command into 1.1's update slot, or 1.1's installers into its backup slot), and the 1.1 bootloader
 * starts it. The boot information says so: 1.1's request page is version 1, and it names the slot the bundle came from. Before the guest starts, the bundle then
 * writes, in this order, the runtime it carries into runtime slot 1, itself (from the 1.1 slot it was loaded from) into PJIT slot 1, and the bootloader it carries
 * at offset 0, and resets the board, which then boots the staged way. None of the three overlaps the slot the bundle is read from.
 *
 * The bootloader goes last and in the order that keeps a board recoverable: its first sector is erased first, which takes away 1.1's boot header, so from then on
 * a power cut leaves the ROM's UART boot ('CCC', docs/getting-started.md) rather than a damaged 1.1 bootloader; then the image, read back; the page with the boot
 * header last. Until that erase, a cut leaves 1.1 booting as before, and the next boot moves again.
 *
 * Copyright (c) 2026 the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include <stdint.h>
#include "pjit_libc.h"
#include "buffee.h"
#include "slot.h"

extern const uint8_t move_boot[], move_boot_end[], move_rt[], move_rt_end[];   /* move_images.S: miniboot.bin and runtime.slot */
int StoreLoad(uint32_t off, uint32_t max, uint32_t magic, void *dst, uint32_t *len, uint32_t *seq);   /* the runtime's store code, built into the payload */
int StoreWrite(uint32_t off, uint32_t max, uint32_t magic, const void *src, uint32_t len, uint32_t seq, uint32_t iface, const char *build);
uint32_t crc32_update(uint32_t crc, const void *buf, uint32_t len);
void EraseSPI(uint32_t addr, int size);                    /* (ERASE_4K = 0) */
void ReadSPIBlock(uint32_t addr, void *buffer, uint8_t len);
void WriteSPIBlock(uint32_t addr, const void *buffer, uint8_t len);
void ctl_hw_init(void);
uint8_t *ctl_stage(void);
void ctl_reboot(void);

#define OLD_BACKUP  0x020000u                               /* 1.1's PJIT slots (its bootloader/src/store.h) */
#define OLD_UPDATE  0x090000u
#define OLD_MAX     0x070000u
#define BOOT_LOAD   0x402F0400u                             /* where the ROM puts the image it boots */
#define RT_IFACE    1u                                      /* bootloader/inc/stage.h */

/* One 256-byte page of the boot image as the flash holds it: the header (the image's length, its load address) and the image, each word most significant byte first. */
static void boot_page(uint32_t off, uint8_t *page)
{
    uint32_t len = (uint32_t)(move_boot_end - move_boot), end = 8 + len;

    for (uint32_t i = 0; i < 256; i += 4) {
        uint32_t pos = off + i, v = 0xFFFFFFFFu;
        if (pos < end) {
            v = pos == 0 ? len : pos == 4 ? BOOT_LOAD : (uint32_t)move_boot[pos - 8] | move_boot[pos - 7] << 8 | move_boot[pos - 6] << 16 | (uint32_t)move_boot[pos - 5] << 24;
            v = __builtin_bswap32(v);
        }
        page[i] = (uint8_t)v, page[i + 1] = (uint8_t)(v >> 8), page[i + 2] = (uint8_t)(v >> 16), page[i + 3] = (uint8_t)(v >> 24);
    }
}

static int page_write(uint32_t off)
{
    static uint8_t page[256], back[256];

    boot_page(off, page);
    WriteSPIBlock(off, page, 128);
    WriteSPIBlock(off + 128, page + 128, 128);
    ReadSPIBlock(off, back, 128);
    ReadSPIBlock(off + 128, back + 128, 128);
    return memcmp(page, back, 256) == 0;
}

/* The bootloader at offset 0, the page with the boot header last: 1 when all of it reads back. */
static int boot_write(void)
{
    uint32_t end = 8 + (uint32_t)(move_boot_end - move_boot);

    for (uint32_t a = 0; a < end; a += 0x1000) EraseSPI(a, 0);         /* sector 0 first: 1.1's boot header goes */
    for (uint32_t off = 256; off < end; off += 256)
        if (!page_write(off)) return 0;
    return page_write(0);
}

void buffee_move11(void)
{
    const volatile uint8_t *bi = BUFFEE_BOOTINFO;
    const slot_hdr_t *rh = (const slot_hdr_t *)move_rt;
    uint32_t old, len = 0, seq = 0;
    int ok = 0;

    if (*(const volatile uint32_t *)bi != 0x544F4F42u || bi[39] != 1 || bi[36] > 1) return;   /* not started from a slot by 1.1's bootloader */
    old = bi[36] ? OLD_UPDATE : OLD_BACKUP;
    printf("[MOVE] started by the 1.1 bootloader from its %s slot: moving the board to the staged boot\n", bi[36] ? "update" : "backup");
    ctl_hw_init();
    if (rh->magic != SLOT_MAGIC_RT || rh->len > (uint32_t)(move_rt_end - move_rt) - SLOT_HDR || ~crc32_update(0xFFFFFFFFu, move_rt + SLOT_HDR, rh->len) != rh->crc) {
        printf("[MOVE] the runtime this bundle carries is damaged: nothing moved\n");
        return;
    }
    printf("[MOVE] the runtime into runtime slot 1\n");
    if (StoreWrite(SLOT_RT1_OFF, SLOT_RT_MAX, SLOT_MAGIC_RT, move_rt + SLOT_HDR, rh->len, rh->seq, rh->iface, rh->build)) {
        printf("[MOVE] runtime slot 1 not written: nothing more moved, 1.1 boots as before\n");
        return;
    }
    printf("[MOVE] this bundle into PJIT slot 1\n");
    if (StoreLoad(old, OLD_MAX, SLOT_MAGIC_PJIT, ctl_stage(), &len, &seq) ||
        StoreWrite(SLOT_PJIT1_OFF, SLOT_PJIT1_MAX, SLOT_MAGIC_PJIT, ctl_stage(), len, 1, RT_IFACE, "PJIT, moved from 1.1")) {
        printf("[MOVE] PJIT slot 1 not written: the bootloader not moved, 1.1 boots as before\n");
        return;
    }
    printf("[MOVE] the bootloader (%u bytes) at offset 0\n", (unsigned)(move_boot_end - move_boot));
    for (int k = 0; k < 3 && !ok; k++) ok = boot_write();
    if (!ok) {
        printf("[MOVE] the bootloader does not read back: the board now starts only over the UART (docs/getting-started.md, 'CCCC'): send miniboot.bin\n");
        return;
    }
    printf("[MOVE] done: resetting the board into the staged boot\n");
    ctl_reboot();
}
