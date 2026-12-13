/*
 * frame.h -- the UART service's frames (docs/buffee/BOOT_STAGES.md): the four-byte key, `[`, a two-character command, `]`. A byte at a time; every byte that
 * turns out not to belong to a frame is handed on, in order, so that a transfer running on the same line loses nothing.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#ifndef FRAME_H
#define FRAME_H
#include <stdint.h>

#define FRAME_KEY "BUF!" /* four different bytes, none of them `[` or `]` */
#define FRAME_LEN 8

#define FRAME_CMD(a, b) ((uint16_t)((a) << 8 | (b)))

typedef struct {
    uint8_t held[FRAME_LEN]; /* the bytes so far that may still be a frame */
    uint8_t n;
} frame_t;

/* Takes one byte. Bytes that are not part of a frame go to out(), in the order they came; a completed frame returns its command (FRAME_CMD of its two
   characters), anything else 0. */
uint16_t frame_feed(frame_t *f, uint8_t b, void (*out)(uint8_t));

/* Hands the bytes held as a possible frame on to out(), in order, and starts afresh. An XMODEM receiver calls it when the line has gone quiet: a block that ends
   in the key's first bytes is otherwise held back until the sender sends more, which it does only after the receiver's answer. */
void frame_release(frame_t *f, void (*out)(uint8_t));

#endif
