/* memtag.h -- the resident tag that adds the board's RAM regions to exec's memory list (memtag.c). */
#ifndef MEMTAG_H
#define MEMTAG_H
#include <stdint.h>

#define MEMTAG_MAX 4 /* regions the tag's table holds */

typedef struct {
    uint32_t base, size;
} memtag_region_t; /* megabyte-aligned, a whole number of megabytes */

/* Writes the RomTag, its 68K init and the table of n regions at t, which the guest sees at address G; returns its length in bytes. */
uint32_t buffee_memtag(uint8_t *t, uint32_t G, const memtag_region_t *rg, unsigned n);

#endif
