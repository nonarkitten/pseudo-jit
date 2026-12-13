/*
 * slot.h -- the flash slots of the staged boot (docs/buffee/BOOT_STAGES.md): where they are, the header in front of each image, its state bytes, and the choice
 * of the slot a stage starts. The choice is plain C with no hardware in it, so the bootloader, the runtime and a host test share it.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#ifndef SLOT_H
#define SLOT_H
#include <stdint.h>

/* the flash: the boot's first 6 MB of 16 */
#define SLOT_BOOT_OFF  0x000000u /* the bootloader: the ROM's boot header, then the image */
#define SLOT_BOOT_MAX  0x010000u
#define SLOT_RT1_OFF   0x010000u /* runtime slot 1 */
#define SLOT_RT2_OFF   0x030000u /* runtime slot 2 */
#define SLOT_RT_MAX    0x020000u
#define SLOT_ROM_OFF   0x100000u /* the MapROM image */
#define SLOT_ROM_MAX   0x100000u
#define SLOT_PJIT1_OFF 0x200000u /* PJIT slot 1 */
#define SLOT_PJIT1_MAX 0x080000u
#define SLOT_PJIT2_OFF 0x280000u /* PJIT slot 2 */
#define SLOT_PJIT2_MAX 0x380000u
#define SLOT_BOOT_END  0x600000u /* the hard disk starts here */

#define SLOT_HDR  0x100u /* the header page; the data follows it */
#define SLOT_TRIES 3u    /* starts an image gets to prove itself */

#define SLOT_MAGIC_RT   0x54524A50u /* 'PJRT' a runtime */
#define SLOT_MAGIC_PJIT 0x544A4A50u /* 'PJJT' a PJIT bundle */
#define SLOT_MAGIC_ROM  0x4D4F5250u /* 'PROM' a ROM image */

/* The header page, little-endian. Its first five words are 1.1's, so a 1.1 slot reads as one with no state. Every state byte is erased (0xFF) when the image is
   written and is programmed to 0 once: a power cut leaves the old state or the new one. */
typedef struct {
    uint32_t magic;   /* +0x00 */
    uint32_t len;     /* +0x04 the data's length */
    uint32_t crc;     /* +0x08 CRC-32 of the data */
    uint32_t seq;     /* +0x0C written, not used for the choice */
    uint8_t bad;      /* +0x10 0: the image is bad */
    uint8_t pad0[3];
    uint8_t good;     /* +0x14 0: the image has proved itself */
    uint8_t pad1[3];
    uint8_t tries[SLOT_TRIES]; /* +0x18 one programmed to 0 per start that has not proved the image */
    uint8_t pad2[5];
    uint32_t iface;   /* +0x20 the interface version: a runtime's own, the one a PJIT bundle needs */
    uint8_t pad3[28];
    char build[64];   /* +0x40 version, date and commit, NUL-terminated */
} slot_hdr_t;

#define SLOT_AT_BAD   0x10u
#define SLOT_AT_GOOD  0x14u
#define SLOT_AT_TRIES 0x18u

/* What a stage found in a slot. valid: the right magic, a length that fits, a matching CRC and (PJIT) the right interface version. */
typedef struct {
    uint8_t valid, bad, good, tries; /* tries: how many try bytes are programmed */
} slot_view_t;

/* What a stage does: start `slot` (1 or 2; 0: neither, wait for slot 1 over XMODEM). Before it starts it programs the try byte `try_at` of that slot (-1:
   none), and it programs slot 2's bad byte first when `bad2` says so. */
typedef struct {
    int slot, try_at, bad2;
} slot_choice_t;

/* The state bytes of a header as a view (valid is the caller's). */
void slot_state(const slot_hdr_t *h, slot_view_t *v);

/* Slot 2 while it is valid, not bad, and good or with a try left; then slot 1 if it is valid, whatever its state; then slot 2 whatever its state, since the
   board never refuses the last valid image it holds; then neither. */
slot_choice_t slot_choose(const slot_view_t *s1, const slot_view_t *s2);

/* CRC-32 (reflected, 0xEDB88320), the one 1.1's slots use: crc = ~slot_crc(~0u, data, len). */
uint32_t slot_crc(uint32_t crc, const void *buf, uint32_t len);

#endif
