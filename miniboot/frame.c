/*
 * frame.c -- the UART service's frame parser (frame.h).
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "frame.h"

static int fits(unsigned pos, uint8_t c) {
    if (pos < 4) return c == (uint8_t)FRAME_KEY[pos];
    if (pos == 4) return c == '[';
    if (pos == 7) return c == ']';
    return 1; /* the command's two characters */
}

uint16_t frame_feed(frame_t *f, uint8_t b, void (*out)(uint8_t)) {
    uint8_t q[FRAME_LEN + 1]; /* bytes still to look at: the new one, or the held ones again after a mismatch */
    unsigned nq = 1, i;
    uint16_t cmd = 0;

    q[0] = b;
    while (nq) {
        uint8_t c = q[0];
        for (i = 1; i < nq; i++) q[i - 1] = q[i];
        nq--;
        if (fits(f->n, c)) {
            f->held[f->n++] = c;
            if (f->n == FRAME_LEN) {
                cmd = FRAME_CMD(f->held[5], f->held[6]);
                f->n = 0;
            }
        } else if (f->n == 0)
            out(c);
        else {
            /* not a frame from held[0]: hand that byte on and look at the rest again, since a frame may start inside it */
            unsigned k = f->n - 1;
            out(f->held[0]);
            for (i = nq; i-- > 0;) q[i + k + 1] = q[i];
            for (i = 0; i < k; i++) q[i] = f->held[i + 1];
            q[k] = c;
            nq += k + 1;
            f->n = 0;
        }
    }
    return cmd;
}

void frame_release(frame_t *f, void (*out)(uint8_t)) {
    for (unsigned i = 0; i < f->n; i++) out(f->held[i]);
    f->n = 0;
}
