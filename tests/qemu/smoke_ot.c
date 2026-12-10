/// @file smoke_ot.c
/// @brief Checks the offset table (OT), the DRSR it points into, and the
///        DT's entries against each other for every opcode; also reports
///        which DT leaders read r1/r2 (extension-word data).
#include "pjit.h"
#include <stdint.h>

extern void emit_opcode_table(void);
extern void qemu_exit(void);

static uint8_t ram_pool[12 * 1024 * 1024] __attribute__((aligned(4096)));

#define BX_LR INSN(0xE12FFF1Eu)
// (w: a code word as loaded; INSN(w) is the instruction)
static int is_b(uint32_t w) {
    w = INSN(w);
    return (w & 0x0F000000u) == 0x0A000000u && (w >> 28) != 0xF;
}
static uint32_t b_target(uint32_t w, uint32_t addr) {
    int32_t imm24 = (int32_t)(INSN(w) << 8) >> 8;
    return addr + 8 + ((uint32_t)imm24 << 2);
}

// Mirrors ext_t in pjit.c; the arena's ext table packs (src << 4) | dst.
enum { X_NONE, X_I16, X_I32, X_D8_AREG, X_D16_PC, X_D8_XPC, X_BDISP, X_COUNT };
static const char *x_name[X_COUNT] = {"-", "I16", "I32", "d8,An,Xn", "d16,PC", "d8,PC,Xn", "bdisp"};

int main(void) {
    printf("=== PJIT smoke test: offset table / DRSR consistency ===\n");
    pjit_cache_init((uint32_t)(ram_pool + sizeof(ram_pool)));
    emit_opcode_table();

    uint32_t drsr_lo = (uint32_t)cpu->drsr, drsr_hi = drsr_lo + 0x200000u;
    int n_separate = 0, bad_leader = 0, bad_range = 0, bad_dt = 0, bad_class = 0, dep_leaders = 0;
    int n_class[4] = {0, 0, 0, 0};
    // [src][dst]: opcodes with extension words; how many have a leader that
    // reads r1 / r2 / neither.
    static int m_all[X_COUNT][X_COUNT], m_r1[X_COUNT][X_COUNT], m_r2[X_COUNT][X_COUNT];
    int with_ext = 0, indep = 0;

    for (uint32_t op = 0; op < 65536; op++) {
        uint32_t *e = pjit_drsr_entry((uint16_t)op);
        uint32_t cls = cpu->ot[op] & 3u;
        n_class[cls]++;

        if ((uint32_t)e < drsr_lo || (uint32_t)e >= drsr_hi || ((uint32_t)e & (DRSR_UNIT - 1))) {
            if (bad_range++ < 5) printf("[FAIL] %04X: DRSR entry %p out of range / misaligned\n", op, e);
            continue;
        }

        // The DT entry (the interpretive path): the opcode's own words (a split entry) or its leader, then the OT's body: a branch to it, `bx lr` for a
        // bare one, the very word of a one-word body, or its first words followed by `bx lr` or a branch to the rest. For the
        // opcodes whose guest-PC handling differs between the worlds the body is one of their own: a branch into the DRSR, or a lone `bx lr`.
        uint32_t *dte = &cpu->opcode_table[op * (DR_DT_BYTES / 4)];
        unsigned own = pjit_arena.form[op] & 0x1F, n = own ? own : 1, k = 0;
        while (n + k < DR_DT_BYTES / 4 - 1 && !is_b(dte[n + k]) && dte[n + k] != BX_LR && dte[n + k] == e[k]) k++;
        uint32_t *w1 = &dte[n + k];
        int ok, separate = 0;
        if (own) ok = own <= DR_DT_BYTES / 4 - 1 && ((*w1 == BX_LR && e[k] == BX_LR) || (is_b(*w1) && b_target(*w1, (uint32_t)w1) == (uint32_t)&e[k]));
        else if (!k && e[1] == INSN(DRSR_PAD))
            ok = (is_b(*w1) && is_b(e[0])) ? (b_target(*w1, (uint32_t)w1) == b_target(e[0], (uint32_t)e)) : (*w1 == e[0]);
        else
            ok = (*w1 == BX_LR && e[k] == BX_LR && (k || e[1] == INSN(DRSR_PAD))) || (is_b(*w1) && b_target(*w1, (uint32_t)w1) == (uint32_t)&e[k]);
        if (!ok) { // a body of its own: skip what was copied of it, then a branch into the DRSR or `bx lr`
            for (w1 = &dte[n]; w1 < &dte[DR_DT_BYTES / 4 - 1] && !is_b(*w1) && *w1 != BX_LR; w1++) {}
            if (is_b(*w1)) {
                uint32_t t = b_target(*w1, (uint32_t)w1);
                if (t >= drsr_lo && t < drsr_hi && !(t & 3)) ok = separate = 1;
            }
            if ((INSN(*w1) >> 28) == 0xE && (INSN(*w1) & 0x0FFFFFF0u) == 0x012FFF10u) ok = separate = 1;
        }
        n_separate += separate;
        if (!ok && bad_dt++ < 5)
            printf("[FAIL] %04X: DT word %u 0x%08X is neither the OT's body nor a branch into the DRSR (%p)\n", op, (unsigned)(w1 - dte), INSN(*w1), e);

        // Length class.
        uint32_t words = pjit_ext_word_count((uint16_t)op);
        if (cls != OT_SPECIAL) {
            uint32_t want = (words == 1) ? OT_LEN_2 : (words == 2) ? OT_LEN_4 : OT_LEN_6;
            if (cls != want && bad_class++ < 5) printf("[FAIL] %04X: class %u but %u words\n", op, cls, words);
        }

        // Which leaders read r1/r2 (informational).
        if (words > 1 && (cpu->opcode_table[op * (DR_DT_BYTES / 4)] != INSN(0xEF000000u | ILLINSTR))) { // SVC #ILLINSTR (cond AL, 1111, imm24)
            uint32_t l = INSN(cpu->opcode_table[op * (DR_DT_BYTES / 4)]);
            unsigned sm = (pjit_arena.ext[op] >> 4) & 15, dm = pjit_arena.ext[op] & 15;
            int r1 = pjit_arm_reads_reg(l, 1), r2 = pjit_arm_reads_reg(l, 2);
            with_ext++;
            m_all[sm][dm]++;
            if (r1) m_r1[sm][dm]++;
            if (r2) m_r2[sm][dm]++;
            if (!r1 && !r2) indep++;
            if (r1 || r2) {
                if (dep_leaders < 6) printf("[AUDIT] %04X leader 0x%08X reads r1/r2 (%u-word insn)\n", op, l, words);
                dep_leaders++;
            }
        }
    }

    printf("[MATRIX] opcodes with extension words, by (src ext, dst ext): total / leader reads r1 / reads r2\n");
    for (unsigned a = 0; a < X_COUNT; a++)
        for (unsigned b = 0; b < X_COUNT; b++)
            if (m_all[a][b]) printf("[MATRIX]   src %-8s dst %-8s : %5d / %5d / %5d\n", x_name[a], x_name[b], m_all[a][b], m_r1[a][b], m_r2[a][b]);
    printf("[AUDIT] %d opcodes have extension words: %d have an ext-independent leader, %d read r1/r2 (fine: interpretive mode runs the extension handler "
           "before the DT)\n",
        with_ext, indep, dep_leaders);
    printf("[TEST] %d opcodes have an interpretive body of their own (guest-PC handling)\n", n_separate);
    printf("[TEST] classes: len2=%d special=%d len4=%d len6=%d\n", n_class[0], n_class[1], n_class[2], n_class[3]);
    printf("[TEST] %d out-of-range, %d DT mismatches, %d class mismatches, %d bad leaders\n", bad_range, bad_dt, bad_class, bad_leader);

    int ok = !bad_range && !bad_dt && !bad_class && !bad_leader;
    printf(ok ? "PASS\n" : "FAIL\n");
    qemu_exit();
    return ok ? 0 : 1;
}
