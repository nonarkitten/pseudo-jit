/// @file smoke_native_bogomips.c
/// @brief The same delay loop as smoke_bogomips.c written in native ARM,
///        as the baseline the JIT's number is measured against.
#include "pjit.h"
#include <stdint.h>

extern void qemu_exit(void);
extern uint32_t read_cntfrq(void);
extern uint32_t read_cntpct_lo(void);
extern void bogo_delay(uint32_t loops);

static uint32_t g_loops;
static uint32_t g_elapsed;

/// BogoMIPS x 100: 2 x loops / (ms x 1000)
__attribute__((noinline)) uint32_t measure(void) {
    uint32_t cntfrq = read_cntfrq();
    g_loops = 1;

    do {
        g_loops *= 2;
        uint32_t start = read_cntpct_lo();
        bogo_delay(g_loops);
        uint32_t end = read_cntpct_lo();
        g_elapsed = end - start;
    } while (g_elapsed < cntfrq);

    uint32_t ms = g_elapsed / (cntfrq / 1000);
    return ms ? g_loops / (5 * ms) : 0;
}

int main(void) {
    printf("=== PJIT smoke test: native ARM bogomips -- JIT comparison baseline ===\n");

    printf("[TEST] warming up (untimed pass, lets QEMU's TCG JIT settle)\n");
    measure();

    printf("[TEST] measuring\n");
    uint32_t centi = measure();

    printf("[TEST] loops = %u, elapsed ticks = %u, CNTFRQ = %u\n", g_loops, g_elapsed, read_cntfrq());
    printf("[TEST] Native ARM BogoMIPS %u.%02u\n", centi / 100, centi % 100);

    printf((centi > 0 && centi < 10000000) ? "PASS\n" : "FAIL\n");
    qemu_exit();
    return 0;
}
