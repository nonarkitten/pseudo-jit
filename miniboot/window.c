/*
 * window.c -- the second-level page table of the platform window (window.h), for a stage that maps it: 256 small pages, each of window.h's ranges at its
 * offset, the rest left unmapped (a fault). RAM is normal memory, write-back (the attributes the runtime's own map gives the on-chip RAM: two mappings of
 * the same memory must agree); IO is shareable device memory that is never executed. Every page is readable and writable at every privilege.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "window.h"

#define SMALL      (1u << 1)
#define XN         (1u << 0)
#define B          (1u << 2)
#define AP_FULL    (3u << 4)
#define TEX(n)     ((uint32_t)(n) << 6)
#define C          (1u << 3)
#define KIND_RAM   (SMALL | AP_FULL | TEX(1) | C | B) /* normal, write-back, write-allocate: as the runtime maps the on-chip RAM */
#define KIND_IO    (SMALL | AP_FULL | B | XN)      /* shareable device */

void window_l2(uint32_t l2[256]) {
    for (int i = 0; i < 256; i++) l2[i] = 0;
#define PAGES_(name, off, pa, n, kind) \
    for (uint32_t k = 0; k < (n); k++) l2[((off) >> 12) + k] = ((uint32_t)(pa) + (k << 12)) | KIND_##kind;
    WINDOW_PAGES(PAGES_)
#undef PAGES_
}
