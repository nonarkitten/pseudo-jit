/// @file smoke_timer.c
/// @brief Checks the ARM generic timer reads that NatFeats' PJIT_CLOCK gives guest code are sane and monotonic before any timing test relies on
///        them.
#include "natfeat.h"
#include "pjit.h"
#include "pjit_compat.h"
#include <stdint.h>

extern void qemu_exit(void);
extern void emit_opcode_table(void);

static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));

// The clock is NatFeats' PJIT_CLOCK (pjit/natfeat.c): A4 holds its ID + 1 (the frequency), A5 its ID + 2 (the count), so a read is
// MOVE.L An,-(A7) ; CLR.L -(A7) ; NF_CALL ; ADDQ.L #8,A7 -> D0.
//   MOVEQ #0,D2                 -- error accumulator
//   <frequency> ; TST.L D0 ; BNE.S +2 ; ADDQ.L #1,D2       -- error 1: the frequency is 0
//   MOVEQ #0,D1 ; <count> ; ADD.L D0,D1                     -- D1 = read 1
//   <count> ; SUB.L D1,D0 ; BCC.S +2 ; ADDQ.L #2,D2         -- error 2: read 2 < read 1
//   TST.L D0 ; BNE.S +2 ; ADDQ.L #4,D2                      -- error 4: no time passed
//   TRAP #15
static uint16_t m68k_program[32] __attribute__((aligned(4)));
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
    uint32_t d2 = BE32(cpu->d2);
    printf("[TEST] D0 (last CNTPCT diff) = 0x%08X, D2 = 0x%08X (want 0x00000000 -- bit0=CNTFRQ zero, bit1=non-monotonic, bit2=zero diff)\n", d0, d2);
    printf(d2 == 0u ? "PASS\n" : "FAIL\n");
    qemu_exit();
}

int main(void) {
    printf("=== PJIT smoke test: PJIT_CLOCK -- CNTFRQ/CNTPCT read by 68K code through NatFeats ===\n");

    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
    emit_opcode_table();

    w(0x7400);
    clock(0x2F0C);
    w(0x4A80);
    w(0x6602);
    w(0x5282);
    w(0x7200);
    clock(0x2F0D);
    w(0xD280);
    clock(0x2F0D);
    w(0x9081);
    w(0x6402);
    w(0x5482);
    w(0x4A80);
    w(0x6602);
    w(0x5882);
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

    cpu->d2 = 0xDEADBEEFu; // poisoned -- must end 0 (no error sentinel written)

    PJIT_TEST_RUN(arm_entry);

    printf("[TEST] unexpectedly returned from JIT'd code -- TRAP #15 exit didn't fire\n");
    printf("FAIL\n");
    qemu_exit();
    return 0;
}
