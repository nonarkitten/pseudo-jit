/// @file blktrans.c
/// @brief The block translator: the 68K code at a guest address becomes one block of ARM code in the block cache's ring. Design: docs/design/BLOCK_RUNTIME.md.
///
/// A block is built from the per-opcode tables of tools/gen/btables.py (btables.s): the generator's sequences, copied after the extension-word prefix,
/// with the flag work nothing reads cut out, D register loads forwarded from registers that still hold them, constant displacements folded into the
/// leader, a Bcc over one or two instructions turned into conditional instructions, and every run of plain instructions scheduled (blksched.c). A block
/// ends at the first BRA, JMP or RTS, at an instruction the interpreter takes, or at a cap; its exit stubs follow its code.
///
/// Three passes over the instructions of a block:
///   1 decode: one item per instruction until a terminator, an instruction the interpreter takes, or a cap. The caps are checked against the worst case of
///     what pass 3 emits, so pass 3 never runs out of room.
///   2 liveness, backward: the flag groups wanted after each plain instruction (bit 0 N Z V C, bit 1 X). A control item wants everything before it; a plain
///     instruction wants what its sequence reads once its dead parts are cut out (the transfer byte of pjit_bv).
///   3 emit: each item's sequence for what is live after it, its prefix, the control code; then the stubs.
///
/// Runs in the router's private world (blk.s: its own stack, the guest's flags parked, E=LE, host interrupts masked).
#define PJIT_TRANSLATOR
#include "armv7.h"
#include "blk.h"
#include "insn.h"
#include "pjit.h"

#ifndef PJIT_BLK_NATCMP
#define PJIT_BLK_NATCMP 1 /* natural-polarity compare + Bcc pairs (0 for an A/B measurement) */
#endif
#ifndef PJIT_BLK_SCHED_MAX
#define PJIT_BLK_SCHED_MAX 1000000 /* a bisecting aid: only regions PJIT_BLK_SCHED_MIN .. PJIT_BLK_SCHED_MAX - 1 are scheduled */
#endif
#ifndef PJIT_BLK_SCHED_MIN
#define PJIT_BLK_SCHED_MIN 0
#endif
#ifndef PJIT_BLK_SCHED_LOG
#define PJIT_BLK_SCHED_LOG 0 /* a log of every scheduled region (tests/qemu/smoke_dhrystone.c prints it) */
#endif
#ifndef PJIT_BLK_PROF
#define PJIT_BLK_PROF 0 /* cycles per translator phase in pjit_blk.prof[] (tests/bbb/bbb_chain.c prints them) */
#endif

/* ---- what the generator wrote (btables.s) and blk.s holds ---- */
extern const uint32_t pjit_bt[65536][2]; /* per opcode: its leader (0 none) and its descriptor */
extern const uint32_t
    pjit_bv[65536]; /* per opcode: bits 7:0 the flag transfer, 27:8 its variant set + 1, 29:28 fold registers, 30 never scheduled, 31 may trap */
extern const uint32_t pjit_bn[4352][2];  /* the natural-polarity forms of CMP / CMPA ($B000-$BFFF) and CMPI ($0C00-$0CFF) */
extern const uint8_t pjit_bfr[8192];     /* a bit per opcode: it reads N Z V C */
extern const uint32_t pjit_bvar[][3][2]; /* per variant set, per live-out 0-2: leader and descriptor */
extern const uint8_t pjit_bvarf[];       /* per variant set: the fold registers of its three variants, two bits each */
extern const uint32_t pjit_binfo[], pjit_bbody[], pjit_bt_helpers[];
extern const uint32_t blk_rtstpl[9], blk_ctpl_a[1], blk_ctpl_b[5], blk_dtpl_a[1], blk_dtpl_b[5], blk_dbtpl[8][8], blk_xtab[64];
extern void pjit_blk_exit(void), pjit_blk_exit_one(void), pjit_blk_exit_b(void), pjit_blk_call_exit(void), pjit_blk_gcall_exit(void), pjit_blk_goto(void);
extern void pjit_platform_code(uint32_t start, uint32_t len);

/* A descriptor: bits 17:0 where the body starts in pjit_bbody / pjit_binfo, 22:18 the leader's forwarding info, 28:23 the body's length, 31:29 the kind. */
enum { K_STOP, K_PLAIN, K_BCC, K_DBCC, K_BSR, K_JSR, K_JMP, K_RTS };
static inline uint32_t d_kind(uint32_t d) {
    return d >> 29;
}
static inline uint32_t d_len(uint32_t d) {
    return d >> 23 & 63;
}

/* An item: the opcode in bits 15:0, the instruction's size in bytes in 23:16, and: */
#define IT_LIVE    0x03000000u /* the flag groups wanted after it */
#define IT_NATCMP  0x04000000u /* a compare and its Bcc, the compare's flags left in natural polarity */
#define IT_SKIPPED 0x08000000u /* an instruction a predicated Bcc skips */
#define IT_PRED    0x10000000u /* that Bcc */
#define IT_LAST    0x20000000u /* the last instruction it skips */
static inline uint32_t it_op(uint32_t x) {
    return x & 0xFFFF;
}
static inline uint32_t it_size(uint32_t x) {
    return x >> 16 & 0xFF;
}

#define TAIL_WORDS (BLK_MAXSTUB * 4 + 24) /* words kept free at the end of a reservation for the stubs and a last instruction */

/* ARM words (as a load of code reads them: insn.h) */
#define A_B         INSN(0xEA000000u)
#define A_BL        INSN(0xEB000000u)
#define A_NOP       INSN(0xE320F000u)
#define A_MOV       INSN(0xE1A00000u) /* mov rd, rm */
#define A_MOV_LR_PC INSN(0xE1A0E00Fu)
#define A_BX_LR     INSN(0xE12FFF1Eu)
#define A_POP_R0    INSN(0xE49D0004u) /* ldr r0, [sp], #4 */
#define A_MOVI      INSN(0xE3A00000u) /* mov rd, #imm */
#define A_MVNI      INSN(0xE3E00000u) /* mvn rd, #imm */
#define A_MOVW      INSN(0xE3000000u)
#define A_MOVT      INSN(0xE3400000u)
#define A_ADDI      INSN(0xE2800000u)                           /* add rd, rn, #imm */
#define A_SUBI      INSN(0xE2400000u)                           /* sub rd, rn, #imm */
#define A_ADD_R3    INSN(0xE0800003u)                           /* add rd, rn, r3 */
#define A_BCC       INSN(0x0A000000u)                           /* b<cond>, the condition 0 */
#define A_D0_LDR    INSN(0xE5154000u | (uint32_t)-CPU_OFF(d0))  /* ldr r4, [r5, #-D0]: block code keeps D0 in r4 */
#define A_D0_STR    INSN(0xE5054000u | (uint32_t)-CPU_OFF(d0))  /* str r4, [r5, #-D0] */
#define A_IPC_STR   INSN(0xE5050000u | (uint32_t)-CPU_OFF(ipc)) /* str r0, [r5, #-IPC] */
_Static_assert(CPU_OFF(d0) < 0 && CPU_OFF(d0) > -4096 && CPU_OFF(ipc) < 0 && CPU_OFF(ipc) > -4096, "D0 and ipc are negative 12-bit offsets from r5");

/* 68K condition -> ARM condition (HI and LS take two ARM branches; T is AL, F is not a branch) */
static const uint8_t cc[16] = {0xE, 0xE, 0x0, 0x0, 0x3, 0x2, 0x1, 0x0, 0x7, 0x6, 0x5, 0x4, 0xA, 0xB, 0xC, 0xD};
/* the same after a compare in natural polarity (C = no borrow): CC = ARM CS, CS = CC, HI and LS single conditions */
static const uint8_t ccn[16] = {0xE, 0xE, 0x8, 0x9, 0x2, 0x3, 0x1, 0x0, 0x7, 0x6, 0x5, 0x4, 0xA, 0xB, 0xC, 0xD};
/* extension words by operand class (1 I16, 2 I32, 3 d8(An,Xn), 4 d16(PC), 5 d8(PC,Xn), 6 d16(An)) */
static const uint8_t extn[16] = {0, 1, 2, 1, 1, 1, 1};

static uint32_t *out; /* the output cursor */

/// A big-endian (guest) halfword.
static inline uint32_t guest16(uint32_t a) {
    uint16_t v = *(const uint16_t *)a;
#ifdef __ARMEB__
    return v;
#else
    return __builtin_bswap16(v);
#endif
}

#if PJIT_BLK_PROF
static inline void pmark(blk_t *b, int phase) {
    uint32_t now;
    __asm__ volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(now));
    b->prof[phase] += now - b->prof_last;
    b->prof_last = now;
}

#else
static inline void pmark(blk_t *b, int phase) {
    (void)b;
    (void)phase;
}
#endif

static void __attribute__((noreturn)) fatal(void) {
    for (;;) __asm__ volatile("bkpt #1");
}

/* ================================================================================================================================================== */
/* emitting words                                                                                                                                       */

static inline void emit(uint32_t w) {
    *out++ = w;
}
static inline void copyw(const uint32_t *w, int n) {
    while (n--) emit(*w++);
}
/// A branch (op: B or BL with its condition) from the output cursor to `dest`.
static inline void emit_br(uint32_t dest, uint32_t op) {
    emit(op | IMM24((dest - (uint32_t)out - 8) >> 2));
}
static inline void movwt(uint32_t base, uint32_t imm, uint32_t rd) {
    emit(base | IMM16(imm) | RD(rd));
}

/// The 12-bit operand field (rotation and byte) that encodes v as an ARM immediate, or -1.
static int32_t rotimm(uint32_t v) {
    for (uint32_t r = 0; r < 16; r++) {
        uint32_t x = v << (2 * r) | (r ? v >> (32 - 2 * r) : 0);
        if (x < 256) return (int32_t)(x | r << 8);
    }
    return -1;
}

/// rd = v (mov, mvn, or movw and movt), as blockasm.load_const.
static void loadc(uint32_t v, uint32_t rd) {
    int32_t f = rotimm(v);
    if (f >= 0) {
        emit(A_MOVI | IMM12(f) | RD(rd));
        return;
    }
    f = rotimm(~v);
    if (f >= 0) {
        emit(A_MVNI | IMM12(f) | RD(rd));
        return;
    }
    movwt(A_MOVW, v & 0xFFFF, rd);
    if (v >> 16) movwt(A_MOVT, v >> 16, rd);
}

/// rd = rn + v, v signed (blockasm.add_const).
static void addc(uint32_t v, uint32_t rd, uint32_t rn) {
    int32_t f;
    if (!v) {
        if (rd != rn) emit(A_MOV | RD(rd) | RM(rn));
        return;
    }
    if ((int32_t)v > 0 && (f = rotimm(v)) >= 0) {
        emit(A_ADDI | IMM12(f) | RD(rd) | RN(rn));
        return;
    }
    if ((int32_t)v < 0 && (f = rotimm(-v)) >= 0) {
        emit(A_SUBI | IMM12(f) | RD(rd) | RN(rn));
        return;
    }
    loadc(v, 3);
    emit(A_ADD_R3 | RD(rd) | RN(rn));
}

/* ================================================================================================================================================== */
/* stubs and the branches to them                                                                                                                      */

enum { S_JUMP, S_ONE, S_CALL, S_BACK, S_GUARD }; /* jump, interpret-one, static call, backward jump (polls), guarded (dynamic) */

static uint32_t stub(blk_t *b, uint32_t target, uint32_t kind) {
    uint32_t i = b->nstub++;
    b->stub_tgt[i] = target;
    b->stub_kind[i] = kind;
    return i;
}

static inline uint32_t jump_kind(uint32_t target, uint32_t next) {
    return target < next ? S_BACK : S_JUMP;
}

/// A branch word (condition and opcode, offset 0) that goes to stub i once the stubs are placed.
static void br_stub(blk_t *b, uint32_t op, uint32_t i) {
    b->site_at[b->nsite] = (uint32_t)out;
    b->site_stub[b->nsite] = i;
    b->nsite++;
    emit(op);
}

/// A static call: the shadow key, the push of the return address, the shadow entry {guest return address, host continuation}, and `bl` the call stub.
static void emit_call(blk_t *b, uint32_t i, uint32_t ret) {
    copyw(blk_ctpl_a, 1);
    loadc(ret, 0);
    copyw(blk_ctpl_b, 5);
    br_stub(b, A_BL, i);
}

/* ================================================================================================================================================== */
/* load forwarding (tools/gen/fwd.py)                                                                                                                   */
/* The D registers live in memory, so each instruction loads its sources and stores its result. pjit_blk.mirror says which of r0-r3 still holds which    */
/* D register slot (a byte per register: n << 4 | part; parts 1 w, 2 h, 3 sh, 4 b, 5 sb, 6 l16, 7 l8); a load of a slot a register mirrors becomes a    */
/* register move or an extend, or disappears. A slot description: n | part << 3 | load << 6 | conditional << 7 | rt << 8.                              */

enum { P_W = 1, P_H, P_SH, P_B, P_SB, P_L16, P_L8 };
#define SD_LOAD 0x40u
#define SD_COND 0x80u
static inline uint32_t sd_n(uint32_t d) {
    return d & 7;
}
static inline uint32_t sd_part(uint32_t d) {
    return d >> 3 & 7;
}
static inline uint32_t sd_rt(uint32_t d) {
    return d >> 8 & 15;
}

/* the byte a part sits at inside the register's big-endian word */
static const uint8_t boff[8] = {0, 0, 2, 2, 3, 3, 2, 3};
/* the extends: uxth, sxth, uxtb, sxtb (actions 2-5) */
static const uint32_t extw[4] = {INSN(0xE6FF0070u), INSN(0xE6BF0070u), INSN(0xE6EF0070u), INSN(0xE6AF0070u)};
/* rows: the part loaded (w h sh b sb); columns: the part a register mirrors; 0 none, 1 mov, 2 uxth, 3 sxth, 4 uxtb, 5 sxtb */
static const uint8_t rules[5][8] = {
    {0, 1, 0, 0, 0, 0, 0, 0},
    {0, 2, 1, 2, 0, 0, 2, 0},
    {0, 3, 3, 1, 0, 0, 3, 0},
    {0, 4, 4, 4, 1, 4, 4, 4},
    {0, 5, 5, 5, 5, 1, 5, 5},
};

static inline void mdrop_reg(blk_t *b, uint32_t r) {
    if (r < 4) b->mirror &= ~(0xFFu << (8 * r));
}
static inline void mset(blk_t *b, uint32_t r, uint32_t e) {
    if (r < 4) b->mirror = (b->mirror & ~(0xFFu << (8 * r))) | e << (8 * r);
}
static inline void mdrop_mask(blk_t *b, uint32_t m) {
    for (int r = 0; r < 4; r++)
        if (m >> r & 1) b->mirror &= ~(0xFFu << (8 * r));
}
static void mdrop_n(blk_t *b, uint32_t n) {
    for (int r = 0; r < 4; r++) {
        uint32_t e = b->mirror >> (8 * r) & 0xFF;
        if (e && e >> 4 == n) b->mirror &= ~(0xFFu << (8 * r));
    }
}

/// A register that mirrors D register n in a way that gives `part`: its number and the action (rules), or -1.
static int mfind(blk_t *b, uint32_t n, uint32_t part, uint32_t *action) {
    for (int r = 0; r < 4; r++) {
        uint32_t e = b->mirror >> (8 * r) & 0xFF;
        if (e && e >> 4 == n && rules[part - 1][e & 15]) {
            *action = rules[part - 1][e & 15];
            return r;
        }
    }
    return -1;
}

/// Is the word a load or store of a D register slot? Its description, or -1. In block code D0 is r4: `mov rd, r4` and the extends of r4 load it,
/// `mov r4, rs` and `bfi r4, rs, #0, #8 / #16` store it (tools/gen/fwd.py slot_r4).
static int32_t slot(uint32_t w) {
    uint32_t d, rt, off, part, load;
    if ((w & INSN(0x0FFF0FF0)) == INSN(0x01A00000)) { // mov rd, rm
        uint32_t rm = RM_OF(w), rd = RD_OF(w);
        if (rm == 4 && rd != 4) {
            d = P_W << 3 | SD_LOAD;
            rt = rd;
            goto done;
        }
        if (rm != 4 && rd == 4) {
            d = P_W << 3;
            rt = rm;
            goto done;
        }
        goto mem;
    }
    if (RM_OF(w) == 4 && RD_OF(w) != 4) { // the extends of r4
        uint32_t m = w & INSN(0x0FFF0FF0);
        rt = RD_OF(w);
        if (m == INSN(0x06AF0070)) {
            d = P_SB << 3 | SD_LOAD;
            goto done;
        }
        if (m == INSN(0x06EF0070)) {
            d = P_B << 3 | SD_LOAD;
            goto done;
        }
        if (m == INSN(0x06BF0070)) {
            d = P_SH << 3 | SD_LOAD;
            goto done;
        }
        if (m == INSN(0x06FF0070)) {
            d = P_H << 3 | SD_LOAD;
            goto done;
        }
    }
    rt = RM_OF(w);
    if ((w & INSN(0x0FFFFFF0)) == INSN(0x07C74010)) {
        d = P_L8 << 3;
        goto done;
    } // bfi r4, rs, #0, #8
    if ((w & INSN(0x0FFFFFF0)) == INSN(0x07CF4010)) {
        d = P_L16 << 3;
        goto done;
    } // bfi r4, rs, #0, #16
mem:  // an r5-based load or store, pre-indexed without writeback
    if (RN_OF(w) != 5 || !(w & INSN(0x01000000)) || (w & INSN(0x00200000))) return -1;
    load = IFIELD(w, 20, 1);
    if ((w & INSN(0x0E000000)) == INSN(0x04000000)) { // ldr / str / ldrb / strb
        off = IMM12_OF(w);
        part = !(w & INSN(0x00400000)) ? P_W : load ? P_B : P_L8;
    } else if (!(w & INSN(0x0E000000))) { // ldrh / strh / ldrsb / ldrsh, immediate offset
        uint32_t sh = IFIELD(w, 5, 2);
        if (!(w & INSN(0x00400000)) || (w & INSN(0x90)) != INSN(0x90) || !sh) return -1;
        off = IMM8HL_OF(w);
        if (sh == 1) part = load ? P_H : P_L16;
        else if (!load)
            return -1; // (ldrd / strd)
        else
            part = sh == 2 ? P_SB : P_SH;
    } else
        return -1;
    if (!(w & INSN(0x00800000))) off = -off;
    off -= CPU_OFF(d0); // relative to D0
    if (off >= 32 || (off & 3) != boff[part]) return -1;
    d = off >> 2 | part << 3 | load << 6;
    rt = RD_OF(w);
done:
    if (COND_OF(w) != 14) d |= SD_COND;
    return (int32_t)(d | rt << 8);
}

/// A word that accesses a D register slot (description sd): a load becomes a move, an extend or nothing when a register holds the slot already.
static void fwd_slot(blk_t *b, uint32_t w, uint32_t sd) {
    uint32_t rt = sd_rt(sd);
    if (sd & SD_COND) { // it may or may not happen
        if (sd & SD_LOAD) mdrop_reg(b, rt);
        else
            mdrop_n(b, sd_n(sd));
        emit(w);
        return;
    }
    if (!(sd & SD_LOAD)) { // a store: every other mirror of that register is stale; rt mirrors what it stored
        b->n_slot_st++;
        emit(w);
        mdrop_n(b, sd_n(sd));
    } else {
        uint32_t act;
        int r;
        b->n_slot_ld++;
        if ((r = mfind(b, sd_n(sd), sd_part(sd), &act)) < 0) emit(w); // no register holds it: the load stays
        else if (act != 1) {
            emit(extw[act - 2] | RD(rt) | RM(r));
            b->n_fwd_ext++;
        } else if ((uint32_t)r != rt) {
            emit(A_MOV | RD(rt) | RM(r));
            b->n_fwd_mov++;
        } else if (b->fwdst & 2)
            emit(A_NOP); // mov rt, rt: nothing, unless a branch inside the instruction must land where it did
        else
            b->n_fwd_del++;
    }
    mdrop_reg(b, rt);
    mset(b, rt, sd_n(sd) << 4 | sd_part(sd));
}

/// One word of a plain instruction that the generator did not describe (a leader, or a barrier): info bits 3:0 the registers of r0-r3 it writes, 4 a barrier.
static void fwd_word(blk_t *b, uint32_t w, uint32_t info) {
    if (b->fwdst & 1) {
        emit(w);
        return;
    }                  // after a branch inside the instruction: copied as it is
    if (info & 0x10) { // a branch or barrier: the map ends here
        b->mirror = 0;
        b->fwdst |= 1;
        emit(w);
        return;
    }
    int32_t sd = slot(w);
    if (sd >= 0) {
        fwd_slot(b, w, (uint32_t)sd);
        return;
    }
    emit(w);                                           // not a slot: what it writes of r0-r3 forgets what that mirrored
    if (RD_OF(w) == 4 || RN_OF(w) == 4) mdrop_n(b, 0); // (a leader that may write D0, as Rd or Rn: more than needed is harmless)
    mdrop_mask(b, info & 15);
}

/// A plain instruction's leader and body, through the forwarder. The generator describes each body word (pjit_binfo: bit 30 a `bl` / `b` to a helper,
/// 31 the instruction has a branch (first word), 29 it writes D0 other than as a slot store, 4 a barrier, 6 a slot access described in bits 19:8, 3:0 the
/// registers of r0-r3 it writes).
static void emit_plain(blk_t *b, uint32_t leader, uint32_t desc) {
    uint32_t n = d_len(desc), at = desc & 0x3FFFF;
    const uint32_t *info = &pjit_binfo[at], *body = &pjit_bbody[at];
    b->fwdst = (n && (info[0] & 0x80000000u)) ? 2 : 0;
    if (leader) fwd_word(b, leader, desc >> 18 & 31);
    for (uint32_t k = 0; k < n; k++) {
        uint32_t w = body[k], fi = info[k];
        if (fi & 0x40000000u) { // `bl <helper>` (0xEB..) or `b <helper>` (0xEC..): aimed at the helper; forwarding ends
            emit_br(pjit_bt_helpers[IFIELD(w, 0, 8)], IFIELD(w, 24, 8) == 0xEB ? A_BL : A_B);
            b->mirror = 0;
            b->fwdst |= 1;
        } else if (b->fwdst & 1)
            emit(w);
        else if (!(fi & 0x50)) { // an ordinary word: what it writes of r0-r3 is not mirrored
            emit(w);
            if (fi & 0x20000000u) mdrop_n(b, 0);
            mdrop_mask(b, fi & 15);
        } else if (!(fi & 0x10))
            fwd_slot(b, w, fi >> 8 & 0xFFF);
        else
            fwd_word(b, w, fi & 0x3F);
    }
}

/// A body copied as it is (a dynamic JMP / JSR's target computation), its helper branches re-aimed.
static void emit_body(uint32_t desc) {
    const uint32_t *w = &pjit_bbody[desc & 0x3FFFF];
    for (uint32_t k = d_len(desc); k; k--, w++) {
        uint32_t top = IFIELD(*w, 24, 8);
        if (top == 0xEB || top == 0xEC) emit_br(pjit_bt_helpers[IFIELD(*w, 0, 8)], top == 0xEB ? A_BL : A_B);
        else
            emit(*w);
    }
}

/* ================================================================================================================================================== */
/* the guest instruction                                                                                                                                */

/// The instruction's size in bytes.
static uint32_t isize(uint32_t op, uint32_t kind) {
    switch (kind) {
    case K_BCC:
    case K_BSR:
        return (op & 0xFF) ? 2 : 4;
    case K_DBCC:
        return 4;
    case K_RTS:
        return 2;
    case K_JSR:
    case K_JMP:
        switch (op & 0x3F) {
        case 0x38:
            return 4;
        case 0x39:
            return 6;
        case 0x3A:
            return 4;
        }
    }
    uint32_t cls = pjit_arena.ext[op]; // the extension words of the source and the destination
    return 2 + 2 * (extn[cls >> 4] + extn[cls & 15]);
}

/// Bcc / BRA / BSR: the target; *pc moves past the instruction.
static uint32_t bdisp(uint32_t op, uint32_t *pc) {
    uint32_t at = *pc;
    int32_t d = (int8_t)op;
    *pc += d ? 2 : 4;
    if (!d) d = (int16_t)guest16(at + 2);
    return at + 2 + d;
}

/// JSR / JMP with a static target (abs.W, abs.L, d16(PC)): the instruction's size and *target, or 0 for a dynamic one.
static uint32_t jstatic(uint32_t op, uint32_t pc, uint32_t *target) {
    switch (op & 0x3F) {
    case 0x38:
        *target = (uint32_t)(int16_t)guest16(pc + 2);
        return 4;
    case 0x39:
        *target = guest16(pc + 2) << 16 | guest16(pc + 4);
        return 6;
    case 0x3A:
        *target = pc + 2 + (int16_t)guest16(pc + 2);
        return 4;
    default:
        return 0;
    }
}

/// The index into pjit_bn of a CMP / CMPA / CMPI, or -1.
static int bn_index(uint32_t op) {
    if (op - 0xB000 < 0x1000) return op - 0xB000;
    if (op - 0x0C00 < 0x100) return op - 0x0C00 + 0x1000;
    return -1;
}

static inline int reads_flags(uint32_t op) {
    return pjit_bfr[op >> 3] >> (op & 7) & 1;
}

/// The extension-word prefix of one operand (blockasm.prefix): its class (1 I16, 2 I32, 3 d8(An,Xn), 4 d16(PC), 5 d8(PC,Xn)) into rd (1 source,
/// 2 destination). *ext is the guest address of its first extension word, advanced past them.
static void prefix(uint32_t cls, uint32_t rd, uint32_t *ext) {
    uint32_t at = *ext;
    switch (cls) {
    case 1:
        loadc((uint32_t)(int16_t)guest16(at), rd);
        *ext += 2;
        break;
    case 2:
        loadc(guest16(at) << 16 | guest16(at + 2), rd);
        *ext += 4;
        break;
    case 4:
        loadc(at + (int16_t)guest16(at), rd);
        *ext += 2;
        break;
    case 3:
    case 5: {
        uint32_t x = guest16(at), xr = x >> 12 & 7, lng = x >> 11 & 1, an = x >> 15 & 1;
        *ext += 2;
        emit(blk_xtab[((an * 2 + lng) * 2 + (rd - 1)) * 8 + xr]); // the index register
        addc((cls == 5 ? at : 0) + (int8_t)x, rd, rd);            // + d8 (+ the extension word's address)
        break;
    }
    }
}

/// Offset folding (blockasm.constfold's `off` rule): when the leader is a [Rn, r1 / r2] load or store whose offset register is the prefix of a constant
/// operand and nothing reads it afterwards, the constant becomes an immediate offset and that prefix is not emitted. Returns the register folded (1 / 2)
/// and the new leader in *leader, or 0.
static uint32_t foldcheck(uint32_t foldmask, uint32_t *leader, uint32_t cls, uint32_t pc) {
    uint32_t l = *leader, rm = RM_OF(l), oc, at, v;
    if (rm == 1 && (foldmask & 0x10000000)) {
        oc = cls >> 4;
        at = pc + 2;
    } else if (rm == 2 && (foldmask & 0x20000000)) {
        oc = cls & 15;
        at = pc + 2 + 2 * extn[cls >> 4];
    } else
        return 0;
    switch (oc) {
    case 1:
        v = (uint32_t)(int16_t)guest16(at);
        break; // abs.W / #imm16 / d16(An): the sign-extended word
    case 2:
        v = guest16(at) << 16 | guest16(at + 2);
        break; // a 32-bit constant
    case 4:
        v = at + (int16_t)guest16(at);
        break; // d16(PC): the word's own address plus the displacement
    default:
        return 0; // an indexed operand: not a constant
    }
    uint32_t u = (int32_t)v < 0 ? 0 : INSN(0x00800000), mag = (int32_t)v < 0 ? -v : v;
    if (l & INSN(0x04000000)) { // ldr / ldrb / str / strb: a 12-bit offset
        if (mag >= 4096) return 0;
        *leader = u | (l & INSN(0xF0000000)) | INSN(0x05000000) | (l & INSN(0x00500000)) | (l & INSN(0x000FF000)) | IMM12(mag);
    } else { // the halfword and signed forms: 8 bits
        if (mag >= 256) return 0;
        *leader = u | (l & INSN(0xF0000000)) | INSN(0x01400000) | (l & INSN(0x00100000)) | (l & INSN(0x000FF000)) | (l & INSN(0xF0)) | IMM8HL(mag);
    }
    return rm;
}

/* ================================================================================================================================================== */
/* the scheduler and predication                                                                                                                        */

#if PJIT_BLK_SCHED_LOG
uint32_t blk_schedlog[1 + 2048 * 3]; /* count, then per region: result, words, a checksum of the words after scheduling */
#endif

/// The plain instructions emitted since pjit_blk.schedstart are reordered in place.
static void sflush(blk_t *b) {
    uint32_t *start = (uint32_t *)b->schedstart;
    if (!start) return;
    pmark(b, 3);
    b->schedstart = 0;
    if (out - start < 4) return;
    uint32_t k = b->n_sched_try++;
    if (k >= PJIT_BLK_SCHED_MAX || k < PJIT_BLK_SCHED_MIN) return;
    uint32_t r = blk_sched(start, out, &b->sched, (uint32_t)CPU_OFF(d0));
    pmark(b, 4);
#if PJIT_BLK_SCHED_LOG
    if (blk_schedlog[0] < 2048) {
        uint32_t *e = &blk_schedlog[1 + 3 * blk_schedlog[0]++], sum = 0;
        for (uint32_t *p = start; p < out; p++) sum = INSN(*p) + (sum >> 7 | sum << 25);
        e[0] = r;
        e[1] = out - start;
        e[2] = sum;
    }
#endif
    if (r) b->n_sched_ok++;
}

/// Predication: the words of the instructions a Bcc skips were emitted after its branch word, unscheduled. If every one of them can run under a condition
/// (condition AL, no branch, no write to pc, no pc-relative operand, no MSR, coprocessor or svc), each gets the inverse of the branch's condition and the
/// run moves one word up over the branch, whose stub and site (the last ones recorded) are dropped. A word that does not run leaves the flags as they were,
/// as a skipped 68000 instruction does. The condition must hold through the whole run, so at most one word may set N Z C V, and it goes last: it is last
/// already, or it leaves its registers as they were (`adds rd, rd, #0` for a MOVE's N and Z, `movs rd, rd`, tst / teq / cmp / cmn) and no word after it
/// writes a register it reads. Otherwise the code stays as emitted. Forwarding forgets r0-r3 either way. The test reads the instructions themselves (INSN of
/// each word: insn.h).
static void pred(blk_t *b) {
    uint32_t *br = (uint32_t *)b->pred, *flagw = 0, reads = 0;
    b->pred = 0;
    b->mirror = 0;
    if (br + 1 >= out) goto no;
    for (uint32_t *p = br + 1; p < out; p++) {
        uint32_t w = INSN(*p), cls = w >> 25 & 7, rn = w >> 16 & 15, rd = w >> 12 & 15, wr = 0, opc = w >> 21 & 15;
        if (w >> 28 != 0xE || cls >= 5) goto no; // already conditional, the unconditional space, b / bl, coprocessor, svc
        if (cls == 4) {                          // ldm / stm: pc as the base, or pc loaded
            if (rn == 15 || (w & 0x00108000) == 0x00108000) goto no;
            if (w & 0x00100000) wr = w & 0xFFFF;
            if (w & 0x00200000) wr |= 1u << rn;
            goto after;
        }
        if (cls == 3 && (w & 0x10)) {
            wr = 1u << rd;
            goto after;
        } // media: no pc, no N Z C V; writes Rd
        if (cls >= 2) goto ldst;
        if (cls == 0 && (w & 0x90) == 0x90) { // (bits 7 and 4 first: a halfword store can look like misc)
            if (w & 0x60) goto ldst;          // an extra load / store
            if (rn == 15) goto no;            // a multiply: Rd is the Rn field (and RdLo the Rd field of a long one)
            wr = 1u << rn;
            if (w & 0x00800000) wr |= 1u << rd;
            if (w & 0x00100000) goto sets;
            goto after;
        }
        if ((w & 0x01900000) == 0x01000000) { // misc: only clz and mrs, which write Rd
            wr = 1u << rd;
            if ((w & 0x0FFF0FF0) == 0x016F0F10 || (w & 0x0FBF0FFF) == 0x010F0000) goto after;
            goto no;
        }
        if (rn == 15) goto no;       // data processing: a pc operand ...
        if (opc - 8 <= 3) goto sets; // (tst / teq / cmp / cmn: no destination, they always set the flags)
        if (rd == 15) goto no;       // ... or a write to pc
        wr = 1u << rd;
        if (w & 0x00100000) goto sets;
        goto after;
    ldst: // ldr / str (and ldrh / strh ...): pc-relative, or a load into pc
        if (rn == 15) goto no;
        if (w & 0x00100000) {
            if (rd == 15) goto no;
            wr |= 1u << rd;
        }
        if (!(w & 0x01000000) || (w & 0x00200000)) wr |= 1u << rn; // (post-indexed, or pre-indexed with writeback: the base is written)
        goto after;
    sets: // a word that sets N Z C V: the only one
        if (flagw) goto no;
        flagw = p;
        if (p + 1 == out) continue;  // the last word: nothing else to know
        if (opc >= 8 && opc <= 11) { // not the last: it must leave its registers as they were. tst / teq / cmp / cmn
            reads = 1u << rn;        // read Rn, and Rm unless the operand is an immediate
            if (!(w & 0x02000000)) {
                if (w & 0x10) goto no; // (a register-shifted operand: not worth it)
                reads |= 1u << (w & 15);
            }
            continue;
        }
        if ((w & 0x0FF00000) == 0x02900000 || (w & 0x0FF00000) == 0x02500000) { // adds / subs rd, rd, #0
            if ((w & 0xFFF) || rn != rd) goto no;
            reads = 1u << rd;
            continue;
        }
        if ((w & 0x0FFF0FF0) == 0x01B00000 && (w & 15) == rd) { // movs rd, rd (register, no shift)
            reads = 1u << rd;
            continue;
        }
        goto no;
    after:                    // a word after the flag-setting one must not write what it reads, nor read the flags
        if (!flagw) continue; // (it will run before it)
        if (wr & reads) goto no;
        if (cls <= 1) {                                             // (only class 0 / 1 reads them: adc / sbc / rsc, rrx, mrs)
            if (opc - 5 <= 2) goto no;                              // adc / sbc / rsc (and, taken for them, some extra loads / stores)
            if ((w & 0x0FBF0FFF) == 0x010F0000) goto no;            // mrs
            if (!(w & 0x02000000) && (w & 0xFF0) == 0x060) goto no; // rrx: ROR #0, no register shift
        }
    }
    { // every word can: the inverse condition, one word up, the flag-setting one last
        uint32_t cond = (*br & INSN(0xF0000000)) ^ INSN(0x10000000), *d = br, last = flagw ? *flagw : 0;
        for (uint32_t *p = br + 1; p < out; p++)
            if (p != flagw) *d++ = (*p & INSN(0x0FFFFFFF)) | cond;
        if (flagw) *d++ = (last & INSN(0x0FFFFFFF)) | cond;
        out--;
        b->nstub--;
        b->nsite--;
        b->n_pred++;
        return;
    }
no:
    b->n_pred_no++;
}

/* ================================================================================================================================================== */
/* the translator                                                                                                                                       */

/// Pass 1's predication: a plain instruction that ends where a Bcc one or two instructions in front of it goes (only plain instructions between) is
/// marked: the Bcc's item IT_PRED, the skipped items IT_SKIPPED, the last of them IT_LAST too. it is past this item, next the address after it.
static int is_bcc_to(uint32_t x, uint32_t at, uint32_t next) {
    if ((x & 0xF000) != 0x6000 || (x >> 8 & 15) < 4) return 0; // a Bcc, not BRA or BSR, not HI or LS (which take two ARM branches)
    int32_t d = (int8_t)x;
    if (!d) d = (int16_t)guest16(at + 2);
    return at + 2 + d == next;
}

static void mark_pred(blk_t *b, uint32_t *it, uint32_t next) {
    uint32_t at = next - it_size(it[-1]), *p = it - 2;
    if (p < b->items || (*p & IT_SKIPPED)) return; // (skipped by another Bcc already)
    at -= it_size(*p);
    if (!is_bcc_to(*p, at, next)) { // else: a plain instruction, with a Bcc over both in front of it?
        if (d_kind(pjit_bt[it_op(*p)][1]) != K_PLAIN || --p < b->items) return;
        at -= it_size(*p);
        if (!is_bcc_to(*p, at, next)) return;
        p[1] |= IT_SKIPPED;
    }
    p[0] |= IT_PRED;
    it[-1] |= IT_SKIPPED | IT_LAST;
}

/// A Bcc after a compare: if the flags are dead on both ways out of the Bcc (the instruction at its target and the one after it do not read N Z V C), the
/// compare can leave the ARM flags in their natural polarity (C = no borrow: one flag-setting instruction instead of mvn / adds / mvns), and the Bcc swaps
/// CS / CC and uses the ARM HI / LS. Pass 3 takes the compare from pjit_bn and the condition from ccn.
static void mark_natcmp(blk_t *b, uint32_t *it, uint32_t op, uint32_t next) {
    if (it - b->items < 2) return; // the Bcc is the first item
    int k = bn_index(it_op(it[-2]));
    if (k < 0 || !pjit_bn[k][1]) return; // not a CMP / CMPA / CMPI, or no natural form
    uint32_t at = next - it_size(it[-1]);
    int32_t d = (int8_t)op;
    if (!d) d = (int16_t)guest16(at + 2);
    if ((uint32_t)(d + 4096) >= 8192) return; // a far target: only code near the branch is looked at (it may not be mapped)
    uint32_t target = at + 2 + d;
    if ((target & 1) || reads_flags(guest16(target)) || reads_flags(guest16(next))) return;
    it[-2] |= IT_NATCMP;
    it[-1] |= IT_NATCMP;
    b->n_fused++;
}

/// The stubs, the branches that go to them, commit and cache maintenance: returns the block's code address.
static uint32_t finish(blk_t *b, uint32_t guest, uint32_t *start) {
    uint32_t n = b->nstub;
    for (uint32_t i = 0; i < n; i++) b->stub_site[i] = 0;
    for (uint32_t s = 0; s < b->nsite; s++) // the first branch site of each stub
        if (!b->stub_site[b->site_stub[s]]) b->stub_site[b->site_stub[s]] = b->site_at[s];
    for (uint32_t i = 0; i < n; i++) {
        uint32_t kind = b->stub_kind[i];
        b->stub_kind[i] = (uint32_t)out; // (from now on: the stub's address)
        if (kind == S_CALL) {            // movw r0, #lo ; movt r0, #hi ; bl pjit_blk_call_exit ; the site
            movwt(A_MOVW, b->stub_tgt[i] & 0xFFFF, 0);
            movwt(A_MOVT, b->stub_tgt[i] >> 16, 0);
            emit_br((uint32_t)pjit_blk_call_exit, A_BL);
            emit(b->stub_site[i]);
        } else if (kind == S_GUARD) { // mov r0, r0 ; bl pjit_blk_gcall_exit ; the target (linking fills it in)
            emit(A_MOV);
            emit_br((uint32_t)pjit_blk_gcall_exit, A_BL);
            emit(BE32(1)); // (an odd guest address: nothing matches it)
        } else {           // mov lr, pc ; b pjit_blk_exit[_one / _b] ; the guest target ; the site
            emit(A_MOV_LR_PC);
            emit_br(kind == S_ONE ? (uint32_t)pjit_blk_exit_one : kind == S_BACK ? (uint32_t)pjit_blk_exit_b : (uint32_t)pjit_blk_exit, A_B);
            emit(b->stub_tgt[i]);
            emit(b->stub_site[i]);
        }
    }
    for (uint32_t s = 0; s < b->nsite; s++) { // every branch site aimed at its stub
        uint32_t *at = (uint32_t *)b->site_at[s], dest = b->stub_kind[b->site_stub[s]];
        *at = (*at & INSN(0xFF000000)) | IMM24((dest - (uint32_t)at - 8) >> 2);
    }
    pmark(b, 5);
    uint32_t code = bc_commit(&b->bc, guest, (uint32_t)(out - start) * 4);
    pmark(b, 6);
    b->n_translated++;
    for (uint32_t a = (uint32_t)start & ~63u; a < (uint32_t)out; a += 64) dccmvau(a);
    dsb();
    for (uint32_t a = (uint32_t)start & ~63u; a < (uint32_t)out; a += 64) icimvau(a);
    dsb();
    isb();
    pmark(b, 7);
    return code;
}

uint32_t blk_translate(uint32_t guest) {
    blk_t *b = &pjit_blk;
    uint32_t pc = guest, est = 0, endkind, *it = b->items;
    pmark(b, 0);
    b->nstub = b->nsite = 0;

    // ---- pass 1: decode ----
    for (;;) {
        if (b->nstub >= BLK_MAXSTUB - 3 || b->nsite >= BLK_MAXSITE - 4 || it - b->items >= BLK_MAXITEM - 2 || pc - guest >= b->src_cap) {
            endkind = 0;
            break;
        }
        uint32_t op = guest16(pc), desc = pjit_bt[op][1], kind = d_kind(desc);
        if (kind == K_STOP) {
            endkind = 1;
            break;
        }
        uint32_t e = est + d_len(desc) + 40; // (the prefix, a few control words)
        if (e > (b->cap - TAIL_WORDS * 4) >> 2) {
            endkind = 0;
            break;
        } // no room for this instruction: the block ends in front of it
        est = e;
        if (kind != K_PLAIN) {
            b->nstub += 1;
            b->nsite += 2;
        } // a control item: up to one stub and two branches to it
        uint32_t size = isize(op, kind);
        *it++ = op | size << 16;
        pc += size;
        if (kind == K_PLAIN) mark_pred(b, it, pc);
        if (kind == K_JMP || kind == K_RTS || (kind == K_BCC && !(op >> 8 & 15))) {
            endkind = 2;
            break;
        }
        if (kind == K_BCC && PJIT_BLK_NATCMP) mark_natcmp(b, it, op, pc);
    }
    pmark(b, 1);
    b->endkind = endkind;
    b->item_end = (uint32_t)it;
    pjit_platform_code(guest, pc - guest);                                     // write detection: the guest range this block was decoded from
    uint32_t *start = (uint32_t *)bc_reserve(&b->bc, (est + TAIL_WORDS) << 2); // the ring space is reserved only now, for what pass 3 can emit at most
    if (!start) fatal();

    // ---- pass 2: liveness, backward ----
    uint32_t live = 3;
    for (uint32_t *p = it; p > b->items;) {
        uint32_t x = *--p, op = it_op(x);
        if (d_kind(pjit_bt[op][1]) != K_PLAIN) {
            live = 3;
            continue;
        }
        *p = (x & ~IT_LIVE) | live << 24;
        live = (pjit_bv[op] & 0xFF) >> (2 * live) & 3; // the groups it wants before it
    }
    pmark(b, 2);

    // ---- pass 3: emit ----
    out = start;
    emit(A_D0_LDR); // the router enters here; a link from block code one word on, with r4 = D0
    b->nstub = b->nsite = 0;
    b->mirror = b->fwdst = b->schedstart = 0;
    pc = guest;
    it = b->items;
    for (;;) {
        pmark(b, 13);
        if (b->pred && (it[-1] & IT_LAST)) pred(b); // the last instruction a predicated Bcc skips has been emitted
        if (it >= (uint32_t *)b->item_end) break;
        uint32_t x = *it++, op = it_op(x), live_out = x >> 24 & 7, size = it_size(x);
        uint32_t leader = pjit_bt[op][0], desc = pjit_bt[op][1];
        if (d_kind(desc) != K_PLAIN) {
            sflush(b);
            b->mirror = 0; // a control item: forwarding knows nothing after it
        } else {
            uint32_t bv = pjit_bv[op];
            if (live_out & 4) { // the compare in its natural-polarity form (its Bcc is the only reader of the flags)
                int k = bn_index(op);
                leader = pjit_bn[k][0];
                desc = pjit_bn[k][1];
            }
            if (bv & 0xC0000000u) { // one the scheduler does not reorder (a branch, a call, an exception): the run before it
                sflush(b);          // is scheduled now, and forwarding forgets r0-r3 (the scheduler renames them)
                b->mirror = 0;
            } else if (!(x & IT_SKIPPED) && !b->schedstart)
                b->schedstart = (uint32_t)out; // (an instruction a predicated Bcc skips is not scheduled)
            if (bv & 0x80000000u) {            // it can raise an exception from inside its sequence: the exception entry takes the
                loadc(pc + size, 0);           // guest PC from cpu->ipc and D0 from cpu_t
                emit(A_IPC_STR);
                b->mirror = 0;
                emit(A_D0_STR);
            }
            b->foldmask = bv & 0x30000000; // the leader's offset-folding registers
            uint32_t set = (bv & 0x0FFFFFFF) >> 8;
            if (!(live_out & 4) && live_out != 3 && set) { // not everything is live after it: its variant, if it has one
                set--;
                b->foldmask = (pjit_bvarf[set] >> (2 * live_out) & 3) << 28;
                leader = pjit_bvar[set][live_out][0];
                desc = pjit_bvar[set][live_out][1];
            }
        }
        uint32_t i, target, cond = op >> 8 & 15;
        switch (d_kind(desc)) {
        case K_PLAIN: { // the extension prefix (into r1 / r2), the leader, the body
            uint32_t cls = pjit_arena.ext[op], ext = pc + 2, fold = 0;
            if (cls) {
                if (b->foldmask) fold = foldcheck(b->foldmask, &leader, cls, pc);
                pmark(b, 9);
                if (fold == 1) ext += 2 * extn[cls >> 4];
                else
                    prefix(cls >> 4, 1, &ext);
                if (fold == 2) ext += 2 * extn[cls & 15];
                else
                    prefix(cls & 15, 2, &ext);
                pmark(b, 10);
                if (cls >= 0x10) mdrop_reg(b, 1); // the prefix wrote r1 / r2 (and r3 as a scratch)
                if (cls & 15) mdrop_reg(b, 2);
                mdrop_reg(b, 3);
                pmark(b, 11);
            }
            emit_plain(b, leader, desc);
            pmark(b, 12);
            pc = ext;
            continue;
        }
        case K_BCC:
            if (x & IT_PRED) b->pred = (uint32_t)out; // a Bcc over one or two plain instructions: its branch word goes here
            target = bdisp(op, &pc);
            i = stub(b, target, jump_kind(target, pc));
            if (!cond) {
                br_stub(b, A_B, i);
                return finish(b, guest, start);
            } // BRA
            if (x & IT_NATCMP) br_stub(b, COND(ccn[cond]) | A_BCC, i);
            else if (cond == 2) {
                emit(INSN(0x2A000000));
                br_stub(b, INSN(0x1A000000), i);
            } // HI: bcs .+8 ; bne stub
            else if (cond == 3) {
                br_stub(b, INSN(0x2A000000), i);
                br_stub(b, INSN(0x0A000000), i);
            } // LS: bcs stub ; beq stub
            else
                br_stub(b, COND(cc[cond]) | A_BCC, i);
            continue;
        case K_DBCC:
            target = pc + 2 + (int16_t)guest16(pc + 2);
            pc += 4;
            i = stub(b, target, jump_kind(target, pc));
            switch (cond) { // the test: to the next instruction, over 8 template words and the branch
            case 1:
                break; // F: none
            case 0:
                emit(INSN(0xEA000008));
                break;
            case 2:
                emit(INSN(0x2A000000));
                emit(INSN(0x1A000008));
                break; // HI: bcs .+8 ; bne next
            case 3:
                emit(INSN(0x2A000009));
                emit(INSN(0x0A000008));
                break; // LS: bcs next ; beq next
            default:
                emit(COND(cc[cond]) | INSN(0x0A000008));
                break;
            }
            copyw(blk_dbtpl[op & 7], 8); // the counter, without touching the flags
            br_stub(b, A_B, i);          // it did not run out: branch
            continue;
        case K_BSR:
            target = bdisp(op, &pc); // pc = the return address: the block goes on there
            emit_call(b, stub(b, target, S_CALL), pc);
            continue;
        case K_JSR:
        case K_JMP: {
            uint32_t sz = jstatic(op, pc, &target);
            if (sz) {
                pc += sz;
                if (d_kind(desc) == K_JSR) {
                    emit_call(b, stub(b, target, S_CALL), pc);
                    continue;
                }
                br_stub(b, A_B, stub(b, target, jump_kind(target, pc)));
                return finish(b, guest, start);
            }
            uint32_t ext = pc + 2; // dynamic: the prefix, then the generator's JMP body leaves the target in r0
            prefix(pjit_arena.ext[op] >> 4, 1, &ext);
            emit_body(desc);
            pc = ext;
            if (d_kind(desc) == K_JSR) { // the shadow entry and the call through a guarded stub; the block goes on at the return address
                copyw(blk_dtpl_a, 1);
                loadc(pc, 3);
                copyw(blk_dtpl_b, 5);
                br_stub(b, A_BL, stub(b, 0, S_GUARD));
                continue;
            }
            br_stub(b, A_B, stub(b, 0, S_GUARD));
            return finish(b, guest, start);
        }
        case K_RTS: // pop, the shadow check inline (a shared `bx lr` predicts worse than one per site)
            pc += 2;
            emit(A_POP_R0);
            copyw(blk_rtstpl, 9);
            emit_br((uint32_t)pjit_blk_goto, A_B);
            emit(A_BX_LR);
            return finish(b, guest, start);
        default:
            fatal();
        }
    }
    sflush(b); // a cap (a jump stub to the next instruction) or one the interpreter takes
    pmark(b, 3);
    br_stub(b, A_B, stub(b, pc, endkind == 1 ? S_ONE : S_JUMP));
    return finish(b, guest, start);
}
