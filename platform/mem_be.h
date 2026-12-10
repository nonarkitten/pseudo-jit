/*
 * mem_be.h — big-endian accessors: one access to 68K (big-endian) memory from C.
 *
 * In a little-endian build C runs E=LE, and each of these is a call into mem_be.S, which wraps the access in
 * SETEND BE / SETEND LE, for the boot and harness code that touches 68K memory now and then; translated and
 * interpreted 68K code runs E=BE throughout instead (docs/design/OVERVIEW.md). In a big-endian build C reads
 * big-endian memory as it is, and each is a plain access.
 */
#ifndef __MEM_BE_H__
#define __MEM_BE_H__

#include <stdint.h>

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
static inline uint8_t read_BE_byte(uint32_t addr) {
    return *(volatile uint8_t *)addr;
}
static inline uint16_t read_BE_word(uint32_t addr) {
    return *(volatile uint16_t *)addr;
}
static inline uint32_t read_BE_long(uint32_t addr) {
    return *(volatile uint32_t *)addr;
}
static inline void write_BE_byte(uint32_t addr, uint32_t data) {
    *(volatile uint8_t *)addr = (uint8_t)data;
}
static inline void write_BE_word(uint32_t addr, uint32_t data) {
    *(volatile uint16_t *)addr = (uint16_t)data;
}
static inline void write_BE_long(uint32_t addr, uint32_t data) {
    *(volatile uint32_t *)addr = data;
}
#else
extern uint8_t read_BE_byte(uint32_t addr);
extern uint16_t read_BE_word(uint32_t addr);
extern uint32_t read_BE_long(uint32_t addr);
extern void write_BE_byte(uint32_t addr, uint32_t data);
extern void write_BE_word(uint32_t addr, uint32_t data);
extern void write_BE_long(uint32_t addr, uint32_t data);
#endif

#endif
