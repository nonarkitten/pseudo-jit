/// @file buffee_hang.c
/// @brief A PJIT bundle that never proves itself: it prints one line and loops with IRQs masked, so nothing feeds the staged boot's watchdog and the board resets
///        1.5 s later. Stored in PJIT slot 2 (tools/buffee/buffee_jtag.py store-slot2), it uses up the slot's three tries; the runtime then marks it bad and starts
///        slot 1 (docs/buffee/BOOT_STAGES.md).
#include <stdint.h>
#include "pjit_libc.h"

int main(void)
{
    printf("[HANG] looping with IRQs masked: the watchdog resets the board\n");
    for (;;) __asm__ volatile("" ::: "memory");
}
