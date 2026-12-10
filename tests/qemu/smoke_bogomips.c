/// @file smoke_bogomips.c
/// @brief Times a 68K delay loop through the JIT and reports BogoMIPS,
///        reading the ARM generic timer through NatFeats' PJIT_CLOCK.
/// @see tests/qemu/smoke_native_bogomips.c for the native-ARM baseline.
#include "natfeat.h"
#include "pjit.h"
#include "pjit_compat.h"
#include <stdint.h>

extern void qemu_exit(void);
extern void emit_opcode_table(void);
extern uint32_t read_cntfrq(void);

static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));

// The clock is NatFeats' PJIT_CLOCK (pjit/natfeat.c): A4 holds its ID + 1 (the frequency), A5 its ID + 2 (the count), so a read is
// MOVE.L An,-(A7) ; CLR.L -(A7) ; NF_CALL ; ADDQ.L #8,A7 -> D0.
//        MOVEQ #1,D1        -- loops = 1
//        <frequency>        -- D0 = the clock's frequency
//        MOVEQ #0,D3 ; ADD.L D0,D3        -- D3 = threshold = one second
// LOOP:  ADD.L D1,D1        -- loops *= 2
//        <count>            -- D0 = start tick
//        MOVEQ #0,D4 ; ADD.L D0,D4        -- D4 = start
//        MOVEQ #0,D5 ; ADD.L D1,D5        -- D5 = loops (inner counter copy)
// DELAY: SUBQ.L #1,D5 ; BNE.S DELAY
//        <count>            -- D0 = end tick
//        SUB.L D4,D0        -- D0 = elapsed = end - start
//        MOVEQ #0,D6 ; ADD.L D0,D6 ; SUB.L D3,D6 ; BCS.S LOOP   -- again while elapsed < threshold
//        MOVEQ #0,D2 ; ADD.L D1,D2        -- D2 = final loops
//        TRAP #15           -- report D0 (elapsed), D2 (loops)
static uint16_t m68k_program[40] __attribute__((aligned(4)));
static int np;

static void write_be16(uint16_t *addr, uint16_t value) {
    uint8_t *b = (uint8_t *)addr;
    b[0] = (uint8_t)(value >> 8);
    b[1] = (uint8_t)(value & 0xFF);
}

static void w(uint16_t v) {
    write_be16(&m68k_program[np++], v);
}
static void clock(uint16_t push) {
    w(push);
    w(0x42A7);
    w(0x7301);
    w(0x508F);
} /* MOVE.L An,-(A7) ; CLR.L -(A7) ; NF_CALL ; ADDQ.L #8,A7 */

void pjit_test_exit(uint32_t d0) {
    uint32_t elapsed_ticks = d0;
    uint32_t loops = BE32(cpu->d2);
    uint32_t cntfrq = read_cntfrq();

    printf("[TEST] loops = %u, elapsed ticks = %u, CNTFRQ = %u\n", loops, elapsed_ticks, cntfrq);

    if (loops == 0 || elapsed_ticks == 0 || cntfrq == 0) {
        printf("FAIL\n");
        qemu_exit();
        return;
    }

    uint32_t ms = elapsed_ticks / (cntfrq / 1000);
    uint32_t centi = ms ? loops / (5 * ms) : 0; // BogoMIPS x 100: 2 x loops / (ms x 1000)

    printf("[TEST] duration = %u ms\n", ms);
    printf("[TEST] PJIT 68K BogoMIPS %u.%02u\n", centi / 100, centi % 100);

    // Sanity, not precision: duration must genuinely be >= 1 second
    // (the loop's own exit condition) and BogoMIPS must be a sane,
    // finite positive number -- this is a smoke test for the
    // *mechanism* (real 68K code driving its own calibration loop
    // through the JIT, timed via real hardware), not a benchmark
    // result to assert an exact figure against.
    printf((ms >= 1000 && centi > 0 && centi < 1000000) ? "PASS\n" : "FAIL\n");
    qemu_exit();
}

int main(void) {
    printf("=== PJIT smoke test: real 68K bogomips measure() loop ===\n");

    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
#ifdef BOGO_INTERP
    pjit_translate_from(0xFFFFFFFFu); // interpretive only
#endif
    emit_opcode_table();

    w(0x7201);
    clock(0x2F0C);
    w(0x7600);
    w(0xD680);
    int loop = np;
    w(0xD281);
    clock(0x2F0D);
    w(0x7800);
    w(0xD880);
    w(0x7A00);
    w(0xDA81);
    w(0x5385);
    w(0x66FC);
    clock(0x2F0D);
    w(0x9084);
    w(0x7C00);
    w(0xDC80);
    w(0x9C83);
    w(0x6500 | (uint8_t)(2 * (loop - np - 1)));
    w(0x7400);
    w(0xD481);
    w(0x4E4F);
    pjit_set_an(4, pjit_natfeat_find("PJIT_CLOCK") + 1);
    pjit_set_an(5, pjit_natfeat_find("PJIT_CLOCK") + 2);

    uint32_t m68k_pc = (uint32_t)m68k_program;
    uint32_t arm_entry = pjit_cache_dispatch(m68k_pc);

    printf("[TEST] pjit_cache_dispatch() returned 0x%08X\n", arm_entry);

    if (!arm_entry) {
        printf("FAIL\n");
        qemu_exit();
        return 0;
    }

    cpu->d2 = 0xDEADBEEFu; // poisoned -- must end 0 (D1's real loop count, not garbage)

    PJIT_TEST_RUN(arm_entry);

    printf("[TEST] unexpectedly returned from JIT'd code -- TRAP #15 exit didn't fire\n");
    printf("FAIL\n");
    qemu_exit();
    return 0;
}
