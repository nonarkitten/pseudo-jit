/// @file natfeat.h
/// @brief Native Features (pjit/natfeat.c): what a platform supplies to add its own.
#ifndef PJIT_NATFEAT_H
#define PJIT_NATFEAT_H
#include <stdint.h>

/// A feature: its name, whether only supervisor code may call it, and its functions: `call(sub, args)` with the sub-function number and the guest address of
/// the first argument (each argument a big-endian long); its return value goes to D0.
typedef struct {
    const char *name;
    int super;
    uint32_t (*call)(uint32_t sub, uint32_t args);
} pjit_natfeat_t;

/// The platform's features, after the basic set (weak: none).
const pjit_natfeat_t *pjit_platform_natfeats(uint32_t *n);
/// What NF_NAME's getFullName says (weak: "PJIT").
const char *pjit_platform_name(void);
/// NF_ID / NF_CALL (call = 0 / 1) with the guest's A7 and whether it is in supervisor mode: in r0 the value for D0, in r1 0 or a vector to raise instead.
uint64_t pjit_natfeat(uint32_t call, uint32_t sp, uint32_t supervisor);
/// The ID of a feature by its name, for host code: 0 if there is none.
uint32_t pjit_natfeat_find(const char *name);
/// The clock PJIT_CLOCK reads (pjit/runtime.s): its frequency in Hz and its count.
uint32_t pjit_clock_hz(void);
uint32_t pjit_clock_count(void);
/// A host string into a guest buffer of `size` bytes, truncated and null-ended: its full length.
uint32_t pjit_natfeat_put_string(const char *s, uint32_t buf, uint32_t size);

#endif
