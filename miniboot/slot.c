/*
 * slot.c -- the state of a slot and the choice of the slot a stage starts (slot.h).
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include <stddef.h>
#include "slot.h"

_Static_assert(offsetof(slot_hdr_t, bad) == SLOT_AT_BAD, "bad byte");
_Static_assert(offsetof(slot_hdr_t, good) == SLOT_AT_GOOD, "good byte");
_Static_assert(offsetof(slot_hdr_t, tries) == SLOT_AT_TRIES, "try bytes");
_Static_assert(offsetof(slot_hdr_t, iface) == 0x20, "interface version");
_Static_assert(offsetof(slot_hdr_t, build) == 0x40 && sizeof(slot_hdr_t) == 0x80, "build text");

void slot_state(const slot_hdr_t *h, slot_view_t *v) {
    v->bad = h->bad == 0;
    v->good = h->good == 0;
    v->tries = 0;
    for (unsigned i = 0; i < SLOT_TRIES; i++) v->tries += h->tries[i] == 0;
}

/* the try byte to program before an image starts: the first unused one, or none when it is good or has used them all */
static int next_try(const slot_view_t *s) {
    return s->good || s->tries >= SLOT_TRIES ? -1 : s->tries;
}

slot_choice_t slot_choose(const slot_view_t *s1, const slot_view_t *s2) {
    slot_choice_t c = {0, -1, 0};

    if (s2->valid && !s2->bad) {
        if (s2->good || s2->tries < SLOT_TRIES) {
            c.slot = 2;
            c.try_at = next_try(s2);
            return c;
        }
        c.bad2 = 1; /* its tries ran out without a good mark */
    }
    if (s1->valid) {
        c.slot = 1;
        c.try_at = next_try(s1);
    } else if (s2->valid)
        c.slot = 2; /* the last valid image: started whatever its state, with nothing programmed */
    return c;
}

uint32_t slot_crc(uint32_t crc, const void *buf, uint32_t len) {
    static uint32_t t[256];
    const uint8_t *p = buf;

    if (!t[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xEDB88320u : c >> 1;
            t[i] = c;
        }
    while (len--) crc = crc >> 8 ^ t[(crc ^ *p++) & 0xFF];
    return crc;
}
