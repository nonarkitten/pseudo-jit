/*
 * xmodem.h -- XMODEM-1K into a flash slot (xmodem.c).
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#ifndef XMODEM_H
#define XMODEM_H
#include <stdint.h>

enum { XM_OK, XM_TIMEOUT, XM_FAILED, XM_TOO_BIG, XM_BAD_IMAGE };

/* Waits up to wait_ms for a transfer and writes the slot image it carries to the slot at `off` (max bytes with the header), whose header must have `magic`.
   XM_OK when the slot holds the image, checked. */
int xmodem_slot(uint32_t off, uint32_t max, uint32_t magic, uint32_t wait_ms);

#endif
