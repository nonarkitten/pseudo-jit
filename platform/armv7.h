/// @file armv7.h
/// @brief The ARMv7-A barriers and cache maintenance by address that C needs after writing code, as inline functions (one instruction each).
///
/// Code written through the data cache reaches instruction fetch in three steps: clean the data cache line to the point of unification (dccmvau), invalidate
/// the instruction cache line (icimvau), and, once every line is done, a dsb, a branch predictor flush (bpiall), a dsb and an isb.
#ifndef PJIT_ARMV7_H
#define PJIT_ARMV7_H
#include <stdint.h>

static inline void dccmvau(uint32_t addr) {
    __asm__ volatile("mcr p15, 0, %0, c7, c11, 1" ::"r"(addr) : "memory");
}
static inline void icimvau(uint32_t addr) {
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 1" ::"r"(addr) : "memory");
}
static inline void bpiall(void) {
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 6" ::"r"(0) : "memory");
}
static inline void dsb(void) {
    __asm__ volatile("dsb" ::: "memory");
}
static inline void isb(void) {
    __asm__ volatile("isb" ::: "memory");
}

#endif
