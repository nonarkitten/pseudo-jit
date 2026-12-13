/* Images kept in the SPI flash next to the staged boot's bootloader (miniboot/slot.h has the layout and the header): the runtime's slots, the two PJIT slots
 * and the MapROM image. Each slot is a 256-byte header page followed by the data at +0x100. The header is written last: a slot interrupted by a power failure
 * has no valid header and is simply absent. Its state bytes (bad, good, the tries) are programmed from erased to 0 without an erase. */
#ifndef STORE_H
#define STORE_H
#include <stdint.h>
#include "slot.h"
enum { STORE_OK = 0, STORE_ABSENT = -1, STORE_BAD_CRC = -2, STORE_TOO_BIG = -3, STORE_VERIFY = -4, STORE_MARKED_BAD = -5 };
uint32_t crc32_update(uint32_t crc, const void *buf, uint32_t len);
/* data, then the header: magic, length, CRC, seq, the interface version and the build text (NUL-terminated, at most 63 characters; 0 for none) */
int StoreWrite(uint32_t off, uint32_t max, uint32_t magic, const void *src, uint32_t len, uint32_t seq, uint32_t iface, const char *build);
int StoreLoad(uint32_t off, uint32_t max, uint32_t magic, void *dst, uint32_t *len, uint32_t *seq);   /* dst may be 0: check only */
int StoreHeader(uint32_t off, uint32_t max, uint32_t magic, slot_hdr_t *h);   /* the header alone (no CRC): STORE_OK, STORE_ABSENT or STORE_MARKED_BAD */
void StoreProgram(uint32_t off, uint32_t at);   /* programs the state byte at off + at to 0 */
void StoreMarkBad(uint32_t off);                /* the slot is skipped from now on, until it is written again */
void StoreErase(uint32_t off);                  /* empties the slot at off */
int StoreWipe(void *scratch, uint32_t scratch_len);    /* erases the whole chip, the bootloader too, and reads every address back: 0 = all erased */
#define STORE_CHECK_SPAN 0x1000000u             /* what StoreWipe reads back: the 24-bit address space (a smaller part repeats itself in it) */
#endif
