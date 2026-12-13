/// @file buffee_slot2.c
/// @brief The `buffee` command's flash path on the board, without anyone at the Amiga: a request block in guest RAM, served by the control page's own code (control.c,
///        bfc_serve) exactly as when the Amiga program writes its address to the control page. PJIT slot 1's bundle, read from the flash, is staged and stored into
///        PJIT slot 2 (BFC_STORE), the status is printed (BFC_STATUS), and the board is reset (BFC_REBOOT): the runtime then starts slot 2 on trial
///        (docs/buffee/BOOT_STAGES.md), and `frame.py ST` shows it good after its third heartbeat. Built with -DBROKEN, one byte in the middle of the bundle is
///        changed before it is stored (with the CRC of what is stored): it no longer unpacks, so the runtime marks slot 2 bad and starts slot 1.
///        Run it once from RAM: tools/buffee/run_local.py build/<variant>/buffee/buffee_slot2.lzt. It writes PJIT slot 2.
#include <stdint.h>
#include "bbb.h"
#include "pjit_libc.h"
#include "buffee.h"
#include "control.h"
#include "slot.h"

int StoreLoad(uint32_t off, uint32_t max, uint32_t magic, void *dst, uint32_t *len, uint32_t *seq);   /* the runtime's store code, built into the payload (bootloader/src/store.h) */
uint32_t crc32_update(uint32_t crc, const void *buf, uint32_t len);
void bfc_serve(uint32_t a);
void ctl_hw_init(void);
uint8_t *ctl_stage(void);

#define REQ_CHIP 0x0007F000u            /* the request block in chip RAM when the board has no RAM region of its own */

static uint32_t guest;                  /* the request block's guest address: the first RAM region of the boot information, else chip RAM */

static void wl(uint32_t a, uint32_t v) { for (int i = 0; i < 4; i++) *(volatile uint8_t *)(a + i) = (uint8_t)(v >> (24 - 8 * i)); }
static uint32_t rl(uint32_t a) { uint32_t v = 0; for (int i = 0; i < 4; i++) v = v << 8 | *(volatile uint8_t *)(a + i); return v; }

/* One request: cmd and three arguments, the reply into the 2 KB after the block; prints the reply and returns the result. */
static int32_t request(uint32_t cmd, uint32_t a0, uint32_t a1, uint32_t a2)
{
    for (uint32_t i = 0; i < 64; i += 4) wl(guest + i, 0);
    wl(guest + 0, BFC_REQ_MAGIC);
    wl(guest + 4, cmd);
    wl(guest + 8, a0);
    wl(guest + 12, a1);
    wl(guest + 16, a2);
    wl(guest + 32, guest + 64);         /* reply */
    wl(guest + 36, 2048);               /* reply_max */
    *(volatile uint8_t *)(guest + 64) = 0;
    bfc_serve(guest);
    printf("---- request %u: result %d; the reply:\n", (unsigned)cmd, (int)rl(guest + 40));
    for (uint32_t i = 64; i < 64 + 2048 && *(volatile uint8_t *)(guest + i); i++) printf("%c", *(volatile uint8_t *)(guest + i));
    return (int32_t)rl(guest + 40);
}

int main(void)
{
    const volatile uint8_t *bi = BUFFEE_BOOTINFO;
    uint32_t len = 0, crc;
    uint8_t *stage = ctl_stage();
    int rc;

    guest = REQ_CHIP;
    if (*(const volatile uint32_t *)bi == 0x544F4F42u && (bi[16] | bi[17]) && !(bi[19] & 2))   /* region 0: base MB, size, flags (B: on the Amiga's bus) */
        guest = (uint32_t)(bi[16] | bi[17] << 8) << 20;
    printf("[SLOT2] the request block at guest %06X\n", (unsigned)guest);
    ctl_hw_init();
    rc = StoreLoad(SLOT_PJIT1_OFF, SLOT_PJIT1_MAX, SLOT_MAGIC_PJIT, stage, &len, 0);
    if (rc) {
        printf("[SLOT2] PJIT slot 1 does not read (%d): nothing stored\n", rc);
        return 1;
    }
#ifdef BROKEN
    stage[len / 2] ^= 0xFF;             /* the bundle no longer unpacks; its CRC is taken after the change, so it is stored */
    printf("[SLOT2] byte %u of the bundle changed\n", (unsigned)(len / 2));
#endif
    crc = ~crc32_update(0xFFFFFFFFu, stage, len);
    printf("[SLOT2] PJIT slot 1's bundle: %u bytes, CRC %08X\n", (unsigned)len, (unsigned)crc);
    rc = request(BFC_STORE, BFC_IMG_PJIT, len, crc);
    request(BFC_STATUS, 0, 0, 0);
    if (rc) {
        printf("[SLOT2] FAIL: the store did not work\n");
        return 1;
    }
    printf("[SLOT2] stored: resetting the board, which starts PJIT slot 2 on trial\n");
    request(BFC_REBOOT, 0, 0, 0);
    return 0;
}
