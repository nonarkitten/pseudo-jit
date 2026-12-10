/// @file slotfill.c
/// @brief The slot fill: the 68K code of one cache-line entry (CLE, 16 guest bytes) becomes ARM code in its slots. Design: docs/design/TIERING.md.
///
/// The slot cache (runtime_dr.s) gives every guest halfword a slot of two ARM words, so a guest address and its host code are a shift apart. A slot that
/// has not been translated holds `bl pjit_fill`; the first time something enters it, the fill translates from that slot to the end of its CLE. An
/// instruction that starts in the CLE finishes even if it spills into the next one, but only the instruction that was entered may spill. Per instruction,
/// in the slots of its guest words (its span):
///     [extension-word prefix: r1 (source) / r2 (destination)] [leader] [body, or bl body], NOPs to the end of the span
/// Control flow to a known address in the same line becomes a plain ARM branch, and one to another line a direct link to it when that line holds its code
/// or is free (a link). The last slot of every line is never written, so code that reaches it goes through the router.
///
/// Runs in the router's private world: the guest's A0-A7 parked in pjit_blk.park, a stack of its own, E=LE, the guest's flags parked in cpu->jmp_cpsr.
/// Host interrupts stay as the guest had them: the interrupt latch reads r5 (the dispatch table), so it is reserved here.
#define PJIT_TRANSLATOR
#include "armv7.h"
#include "insn.h"
#include "pjit.h"
#include <arm_acle.h>

/* r5 holds the dispatch table here as everywhere in the guest's world: the state and the tables are reached from it (offsets, not addresses that
   would take a register or a load each) */
register uint8_t *dt_base asm("r5");
#undef cpu
#define cpu   ((cpu_t *)(dt_base - sizeof(cpu_t)))
#define ARENA ((pjit_arena_t *)(dt_base - __builtin_offsetof(pjit_arena_t, dt)))

#ifndef PJIT_TIER_T
#define PJIT_TIER_T 64 /* taken-transfer events at one target before it is promoted to a block (0 = never), as in runtime_dr.s */
#endif
#if PJIT_TIER_T
#define TIER_TB (PJIT_TIER_T <= 2 ? 1 : 32 - __builtin_clz(PJIT_TIER_T - 1)) /* the smallest TB with 2^TB >= PJIT_TIER_T */
#define TIER_K  ((1 << TIER_TB) + 1 - PJIT_TIER_T)                           /* a new target's first count */
extern uint8_t pjit_bcount[4096];
extern void pjit_d_bcount(void);
#endif

#define LINK_MAX   64    /* lines that may hold direct links at once: an eviction invalidates all of them (about 75 cycles each) */
#define VEC_INTERP 0x120 /* PJIT_VEC_INTERP: `svc #VEC_INTERP` interprets the instruction whose first slot it is in */

extern void pjit_fill(void), pjit_rts_fast(void), pjit_jsr_ind(void), pjit_pcx(void);
extern uint16_t pjit_cle_tags[];
extern void pjit_fill_done(uint32_t r) __attribute__((noreturn)); /* runtime_dr.s: the way back, r = the host address to run or the guest address | 1 */

/* ARM words (as a load of code reads them: insn.h) */
#define A_B        INSN(0xEA000000u)
#define A_BL       INSN(0xEB000000u)
#define A_BCC      INSN(0x0A000000u) /* b<cond>, the condition 0 */
#define A_BLCC     INSN(0x0B000000u) /* bl<cond> */
#define A_NOP      INSN(0xE320F000u) /* the architectural NOP hint: `mov r0, r0` would wait on r0 */
#define A_MOVW     INSN(0xE3000000u)
#define A_MOVT     INSN(0xE3400000u)
#define A_PUSH_R0  INSN(0xE52D0004u) /* str r0, [sp, #-4]! */
#define A_POP_R0   INSN(0xE49D0004u) /* ldr r0, [sp], #4 */
#define A_SXTH     INSN(0xE6BF0070u) /* sxth rd, rm */
#define A_SXTAH    INSN(0xE6B00070u) /* sxtah rd, rn, rm */
#define A_ADD      INSN(0xE0800000u) /* add rd, rn, rm */
#define A_ADDI     INSN(0xE2800000u) /* add rd, rn, #imm */
#define A_SUBI     INSN(0xE2400000u) /* sub rd, rn, #imm */
#define A_LDR_R5   INSN(0xE5150000u) /* ldr rt, [r5, #-imm] */
#define A_STR_R5   INSN(0xE5050000u) /* str rt, [r5, #-imm] */
#define A_LDRSH_R5 INSN(0xE15500F0u) /* ldrsh rt, [r5, #-imm8] */
#define A_LDR_IMM  INSN(0xE5100000u) /* ldr rt, [rn, #-imm]: | A_U to add */
#define A_STR_IMM  INSN(0xE5000000u)
#define A_U        INSN(0x00800000u) /* a load / store's U bit: the offset is added */

#define CACHE      ((uint32_t)cpu->cache_data)
#define SPAN_MASK  ((1u << DR_SPAN_SHIFT) - 1)
#define CLE_HBYTES (1u << DR_CLE_HSHIFT)

/* What the fill of one CLE works with: a local of pjit_fill_c, reached through `f` by the per-instruction routines, which are all inlined into it, so that
   it lives in registers (as statics, every store of a slot word could alias them and every call wrote them back). */
typedef struct {
    uint32_t *out;             /* the host write cursor */
    uint32_t gp;               /* the guest read cursor */
    uint32_t *start;           /* where the instruction being translated starts */
    uint32_t g0;               /* the guest address of the entry slot */
    uint32_t op, n, ext;       /* the instruction: opcode, guest words, (source << 4) | destination extension modes */
    uint32_t fold;             /* its leader with a constant displacement folded in, or 0 */
    uint32_t claimed;          /* this fill has claimed a line for a link (a claim costs about 16,000 cycles: one per fill) */
    uint32_t mv_load, mv_base; /* MOVEM to or from (An) / d16(An): 1 memory to registers; the base register */
    int32_t mv_off;            /* ... and the next register's offset from it */
} fill_t;

#define INL static inline __attribute__((always_inline))

/* an instruction's length in guest words by its extension byte (source mode << 4 | destination mode): 1 + the words each mode takes, which for none, I16,
   I32, (d8,An,Xn), (d16,PC), (d8,PC,Xn), BDISP are 0, 1, 2, 1, 1, 1, 1, 0 */
#define WORDS(m) (0x01111210u >> ((m) & 7) * 4 & 15)
#define LEN(e)   (1 + WORDS((e) >> 4) + WORDS(e))
#define LEN4(e)  LEN(e), LEN(e + 1), LEN(e + 2), LEN(e + 3)
#define LEN16(e) LEN4(e), LEN4(e + 4), LEN4(e + 8), LEN4(e + 12)
static const uint8_t lentab[128] = {LEN16(0), LEN16(16), LEN16(32), LEN16(48), LEN16(64), LEN16(80), LEN16(96), LEN16(112)};
/* 68K condition -> ARM condition (HI and LS have none: 2 and 3 are never looked up; 1 is BSR) */
static const uint8_t cctab[16] = {0xE, 0xF, 0, 0, 3, 2, 1, 0, 7, 6, 5, 4, 0xA, 0xB, 0xC, 0xD};

#ifdef FILLSTAT
uint32_t pjit_fillstat[6][32]; /* instructions filled, by guest words (5 = 5 or more) and the words of their span that are not NOPs (31 = 31 or more) */
#endif

/// A big-endian (guest) halfword, zero- or sign-extended. (rev16 of a zero-extended halfword leaves the upper half zero: one instruction where
/// __builtin_bswap16 takes two.)
static inline uint32_t guest16(uint32_t a) {
#ifdef __ARMEB__
    return *(const uint16_t *)a;
#else
    return __rev16(*(const uint16_t *)a);
#endif
}

static inline int32_t guest16s(uint32_t a) {
#ifdef __ARMEB__
    return *(const int16_t *)a;
#else
    return __revsh(*(const int16_t *)a);
#endif
}

static inline uint32_t xlat(uint32_t g) {
    return ((const uint16_t *)cpu->xlat)[g >> 20];
}
static inline uint32_t line_of(uint32_t g) {
    return g >> DR_CL_SHIFT & (DR_CL_COUNT - 1);
}
static inline uint32_t slot_of(uint32_t g) {
    return CACHE + ((g & SPAN_MASK) << DR_G2H_SHIFT);
}
/// A branch (B or BL with its condition, `kind`) at `at` to `dest`.
static inline uint32_t branch(const uint32_t *at, uint32_t dest, uint32_t kind) {
    return kind | IMM24((dest - (uint32_t)at - 8) >> 2);
}

INL uint32_t *span_end(fill_t *f) {
    return f->start + (f->n << DR_SLOT_SHIFT) / 4;
}
INL void emit(fill_t *f, uint32_t w) {
    *f->out++ = w;
}
INL void emit_br(fill_t *f, uint32_t dest, uint32_t kind) {
    emit(f, branch(f->out, dest, kind));
}
INL void movwt(fill_t *f, uint32_t base, uint32_t rd, uint32_t imm) {
    emit(f, base | RD(rd) | IMM16(imm));
}
INL void const32(fill_t *f, uint32_t rd, uint32_t v) {
    movwt(f, A_MOVW, rd, v & 0xFFFF);
    movwt(f, A_MOVT, rd, v >> 16);
}

/// NOPs up to `to`.
INL void pad(fill_t *f, const uint32_t *to) {
    while (f->out < to) emit(f, A_NOP);
}
/// NOPs so that the next word written is the last of the span: a `bl` to a shared body must be, as lr is then the start of the next slot, which is how
/// the exception and branch cores find the guest PC.
INL void pad_last(fill_t *f) {
    pad(f, span_end(f) - 1);
}

/// Cleans [a, end) to the point of unification and invalidates it in the instruction cache. No branch predictor flush: a stale entry for rewritten code
/// only costs a misprediction, and emptying the whole predictor on every fill made every later branch mispredict.
static void flush(uint32_t a, uint32_t end) {
    a &= ~63u;
    for (uint32_t p = a; p < end; p += 64) dccmvau(p);
    dsb();
    for (uint32_t p = a; p < end; p += 64) icimvau(p);
    dsb();
    isb();
}

/// Sets the 32 CLE tags of a line to 0xFFFF (not valid).
static inline void cle_tags_clear(uint32_t line) {
    uint32_t *t = (uint32_t *)&pjit_cle_tags[line * 32];
#pragma GCC unroll 16
    for (int i = 0; i < 16; i++) t[i] = 0xFFFFFFFF;
}

/// Makes the line `line` the tag `tag`'s. If it holds another address's code that is an eviction, and every line that holds a direct link is invalidated
/// first (a link into the evicted line would run the new code at the old address). None of its CLEs is valid then: each becomes `bl pjit_fill` words when
/// something first enters it (cle_validate).
static void claim_line(uint32_t line, uint32_t tag) {
    uint16_t *tags = cpu->tags;
    uint32_t old = tags[line];
    if (old != 0xFFFF && old != tag) {
        ARENA->links.evictions++;
        uint32_t k = ARENA->links.count;
        if (k) {
            for (uint32_t i = 0; i < k; i++) {
                uint32_t l = ARENA->links.list[i];
                tags[l] = 0xFFFF;
                cle_tags_clear(l);
            }
            for (uint32_t i = 0; i < k; i++) ARENA->links.flag[ARENA->links.list[i]] = 0;
            ARENA->links.invalidated += k;
            ARENA->links.count = 0;
        }
    }
    tags[line] = tag;
    cle_tags_clear(line);
}

/// Makes the CLE that holds host address `a` enterable: unless it carries its line's tag already, its words become `bl pjit_fill` and it takes the line's
/// tag in pjit_cle_tags, which the router's fast path and pjit_rts_fast read. Its line must be claimed. Everything that can lead into a CLE validates it
/// first: the router, the fill of the CLE before it (fall-through, the entered instruction's spill), a branch within the line and a link. `clean`: clean
/// and invalidate it (the fill's own CLEs are flushed with what it writes, at the end).
static void cle_validate(uint32_t a, int clean) {
    uint32_t off = a - CACHE;
    uint32_t cle = off >> DR_CLE_HSHIFT;
    uint32_t tag = cpu->tags[off >> DR_HL_SHIFT];
    if (pjit_cle_tags[cle] == tag) return;
    pjit_cle_tags[cle] = tag;
    uint32_t *w = (uint32_t *)(CACHE + (cle << DR_CLE_HSHIFT));
    uint32_t d = ((uint32_t)pjit_fill - (uint32_t)w - 8) >> 2;
    if ((d & 0xFF) >= 15) { /* the 16 offsets differ in their low byte only, a field of its own in either byte order: one word made, the rest by subtraction */
        uint32_t b0 = A_BL | IMM24(d);
#pragma GCC unroll 16
        for (int i = 0; i < 16; i++) w[i] = b0 - IMM8(i);
    } else {
#pragma GCC unroll 16
        for (int i = 0; i < 16; i++) w[i] = branch(&w[i], (uint32_t)pjit_fill, A_BL);
    }
    if (clean) flush((uint32_t)w, (uint32_t)(w + 16));
}

#define LINK_STOP    1u /* fill_link: a second line to claim; the instruction is left for the next fill */
#define LINK_CLAIMED 2u /* ... | this one claimed the target's line */

/// A direct link to guest address t from the line of g0: the host address of its slot (| LINK_CLAIMED if it claimed the target's line), 0 if it cannot be
/// linked (not translated, odd, a jump-table vector, its line holds another address's code, too many lines hold links), or LINK_STOP. A free target line
/// is claimed on the spot, once per fill (`claimed`: this fill has). The line this fill is in is recorded as holding a link (see claim_line).
static uint32_t fill_link(uint32_t t, uint32_t g0, uint32_t claimed) {
    if (!xlat(t) || (t & 1)) return 0;
    if (guest16(t) == 0x4EF9) return 0; /* a jump-table vector (JMP abs.L) is never linked to: the router follows it (pjit_goto_miss) */
    uint32_t own = line_of(g0);
    if (!ARENA->links.flag[own] && ARENA->links.count >= LINK_MAX) return 0;
    uint32_t tl = line_of(t), tt = t >> DR_TAG_SHIFT;
    uint32_t old = cpu->tags[tl], now = 0;
    if (old != tt) {
        if (old != 0xFFFF) return 0; /* another address's code lives there: the router */
        if (claimed) return LINK_STOP;
        /* write detection: a free line is claimed for a link only in a page the platform already watches (pjit_goto_miss announces one); otherwise the
           router claims it on its first entry and announces it, or the page's writes would go unseen */
        const uint32_t *bits = (const uint32_t *)cpu->codebits;
        uint32_t x;
        if (bits && (x = xlat(t)) != 0) {
            uint32_t at = (x - 1) << 20 | (t & 0xFFFFF);
            if (!(bits[at >> 12] >> (at >> 7 & 31) & 1)) return 0;
        }
        claim_line(tl, tt);
        now = LINK_CLAIMED;
    }
    if (!ARENA->links.flag[own]) {
        ARENA->links.flag[own] = 1;
        ARENA->links.list[ARENA->links.count++] = own;
    }
    ARENA->links.made++;
    uint32_t h = slot_of(t);
    cle_validate(h, 1);
    return h | now;
}

/// fill_link from the fill: 0, LINK_STOP or the target's slot.
INL uint32_t link(fill_t *f, uint32_t t) {
    uint32_t h = fill_link(t, f->g0, f->claimed);
    if (h == LINK_STOP) return h;
    f->claimed |= h >> 1 & 1;
    return h & ~LINK_CLAIMED;
}

/* ================================================================================================================================================== */
/* the extension-word prefix                                                                                                                            */

/// Folds a constant 16-bit displacement into the leader when the leader only uses it as the offset register of a load or store: `ldr r0, [sp, #16]` in
/// place of `movw r1, #16 ; sxth r1, r1 ; ldr r0, [sp, r1]`. role: 1 the source (offset register r1), 2 the destination (r2). A word or byte access
/// reaches +-4095, a halfword or signed byte one +-255. Returns 1 if folded (the leader is in f->fold, the guest cursor past the word).
INL int try_fold(fill_t *f, uint32_t role, uint32_t mode) {
    if (mode != 1 || !(ARENA->fold[f->op] & role)) return 0; /* EXT_I16: d16(An), absolute short, immediate word */
    uint32_t w = ARENA->dt[f->op * 4];
    if (RM_OF(w) != role) return 0;
    int32_t d = guest16s(f->gp);
    uint32_t mag = d < 0 ? -d : d;
    if ((w & INSN(0x0E000000)) == INSN(0x06000000)) { /* ldr / str / ldrb / strb with a register offset: no shift, P = 1, W = 0 */
        if ((w & INSN(0x0FF0)) || (w & INSN(0x01200000)) != INSN(0x01000000) || mag >= 4096) return 0;
        w = (w & ~INSN(0x02800FFFu)) | IMM12(mag);
    } else { /* ldrh / strh / ldrsb / ldrsh with a register offset (SH = 00 would be SWP) */
        if ((w & INSN(0x0E400F90)) != INSN(0x90) || !(w & INSN(0x60)) || (w & INSN(0x01200000)) != INSN(0x01000000) || mag >= 256) return 0;
        w = (w & ~INSN(0x00800F0Fu)) | INSN(0x00400000) | IMM8HL(mag);
    }
    if (d >= 0) w |= A_U;
    f->fold = w;
    f->gp += 2;
    return 1;
}

/// (d8,An,Xn) in at most two words: rd = the index (loaded from cpu_t, or sign-extended from its register), then rd = rd +- d8; a long index in a register
/// goes straight into `add rd, Xn, #d8`. D registers are in cpu_t, A0-A7 are r6-r13.
INL void ea_d8(fill_t *f, uint32_t rd, uint32_t x) {
    uint32_t r = x >> 12 & 15, idx = rd;
    if (r >= 8) {
        r -= 2; /* A(n) is r(6 + n) */
        if (x & 0x800) idx = r;
        else
            emit(f, A_SXTH | RD(rd) | RM(r));
    } else {
        uint32_t off = 64 - 4 * r; /* the register's offset below r5 */
        if (x & 0x800) emit(f, A_LDR_R5 | RD(rd) | IMM8(off));
        else {
            off -= 2;
            emit(f, A_LDRSH_R5 | RD(rd) | IMM8HL(off));
        } /* the low word of a big-endian long */
    }
    int32_t d = (int8_t)x;
    if (d == 0 && idx == rd) return;
    emit(f, (d >= 0 ? A_ADDI : A_SUBI) | RN(idx) | RD(rd) | IMM8(d < 0 ? -d : d));
}

/// (d8,PC,Xn): the extension word's address + d8 as a constant, then the index in one word, so that a 2-word instruction is four words with a `bl` to its DT
/// entry: a register index is `add rd, rd, Xn` (long) or `sxtah rd, rd, Xn` (word), a D register in cpu_t is `bl pjit_pcx + 16 * (16 * (rd is r2) + 8 * long +
/// n)`.
INL void ea_d8pc(fill_t *f, uint32_t rd, uint32_t x, uint32_t at) {
    const32(f, rd, at + (int8_t)x);
    uint32_t r = x >> 12 & 15;
    if (r >= 8) {
        r -= 2;
        emit(f, (x & 0x800 ? A_ADD : A_SXTAH) | RN(rd) | RD(rd) | RM(r));
    } else {
        r += (x & 0x800) >> 8;
        if (rd == 2) r += 16;
        emit_br(f, (uint32_t)pjit_pcx + r * 16, A_BL);
    }
}

/// The code that leaves an extension value in rd (r1 the source, r2 the destination), from the guest cursor on.
///     I16     movw rd, #imm ; sxth rd, rd             BDISP, (d16,PC)  movw ; movt  (a 32-bit constant)
///     I32     movw rd, #lo ; movt rd, #hi             (d8,An,Xn), (d8,PC,Xn)  see ea_d8, ea_d8pc
INL void emit_ea(fill_t *f, uint32_t mode, uint32_t rd) {
    /* a chain of compares, the common modes first, not a switch: GCC makes a table jump of that, which the A8 predicts by its last target alone */
    uint32_t at = f->gp;
    if (mode == 1) {
        movwt(f, A_MOVW, rd, guest16(at));
        emit(f, A_SXTH | RD(rd) | RM(rd));
        f->gp += 2;
    } else if (mode == 2) {
        movwt(f, A_MOVW, rd, guest16(at + 2));
        movwt(f, A_MOVT, rd, guest16(at));
        f->gp += 4;
    } else if (mode == 3) {
        ea_d8(f, rd, guest16(at));
        f->gp += 2;
    } else if (mode == 4) {
        const32(f, rd, at + guest16s(at));
        f->gp += 2;
    } else if (mode == 5) {
        ea_d8pc(f, rd, guest16(at), at);
        f->gp += 2;
    } else if (mode == 6) {
        const32(f, rd, guest16s(at) - 2);
        f->gp += 2;
    } /* Bcc / BRA.W: the sign-extended displacement - 2 */
}

/* ================================================================================================================================================== */
/* MOVEM.L in the slots                                                                                                                                 */

static inline uint32_t popcount(uint32_t x) {
    uint32_t k = 0;
    for (; x; x &= x - 1) k++;
    return k;
} /* (no libgcc) */

/// MOVEM.L with A7 as the base, a mask without A7 that fits the two slots (2 words per D register, 1 per A register): the transfer as single LDR / STR. No
/// call, no alignment guard (single accesses do not fault on a half-aligned stack). Save order A6..A0 then D7..D0 (-(A7)), restore D0..D7 then A0..A6; D
/// registers go in pairs (both loads, then both stores). m: the mask in D0..A7 order.
INL int movem_inline(fill_t *f, uint32_t m, int restore) {
    if (m & 0x8000) return 0;
    if (2 * popcount(m & 0xFF) + popcount(m >> 8) > 2 * DR_SLOT_BYTES / 4) return 0;
    uint32_t pend = 0xFF; /* a D register waiting for its partner */
    if (!restore) {
        for (int k = 6; k >= 0; k--)
            if (m >> 8 >> k & 1) emit(f, A_PUSH_R0 | RD(6 + k));
        for (int k = 7; k >= 0; k--) {
            if (!(m >> k & 1)) continue;
            if (pend == 0xFF) {
                pend = k;
                continue;
            }
            emit(f, A_LDR_R5 | IMM8(64 - 4 * pend));
            emit(f, A_LDR_R5 | RD(1) | IMM8(64 - 4 * k));
            emit(f, A_PUSH_R0);
            emit(f, A_PUSH_R0 | RD(1));
            pend = 0xFF;
        }
        if (pend != 0xFF) {
            emit(f, A_LDR_R5 | IMM8(64 - 4 * pend));
            emit(f, A_PUSH_R0);
        }
    } else {
        for (int k = 0; k < 8; k++) {
            if (!(m >> k & 1)) continue;
            if (pend == 0xFF) {
                pend = k;
                continue;
            }
            emit(f, A_POP_R0);
            emit(f, A_POP_R0 | RD(1));
            emit(f, A_STR_R5 | IMM8(64 - 4 * pend));
            emit(f, A_STR_R5 | RD(1) | IMM8(64 - 4 * k));
            pend = 0xFF;
        }
        if (pend != 0xFF) {
            emit(f, A_POP_R0);
            emit(f, A_STR_R5 | IMM8(64 - 4 * pend));
        }
        for (int k = 0; k < 7; k++)
            if (m >> 8 >> k & 1) emit(f, A_POP_R0 | RD(6 + k));
    }
    pad(f, span_end(f));
    return 1;
}

/// ldr / str rt, [base, #off]; off += 4
INL void mv_mem(fill_t *f, uint32_t rt) {
    uint32_t w = (f->mv_load ? A_LDR_IMM : A_STR_IMM) | RN(f->mv_base) | RD(rt);
    w |= f->mv_off >= 0 ? A_U | IMM12(f->mv_off) : IMM12(-f->mv_off);
    f->mv_off += 4;
    emit(f, w);
}

/// D register dn to or from rt: `str rt, [r5, #-(64 - 4n)]` when loading the registers, `ldr` when storing them
INL void mv_dreg(fill_t *f, uint32_t dn, uint32_t rt) {
    emit(f, (f->mv_load ? A_STR_R5 : A_LDR_R5) | RD(rt) | IMM8(64 - 4 * dn));
}
/// a D register on its own
INL void mv_one(fill_t *f, uint32_t dn) {
    if (!f->mv_load) {
        mv_dreg(f, dn, 0);
        mv_mem(f, 0);
    } else {
        mv_mem(f, 0);
        mv_dreg(f, dn, 0);
    }
}

/// MOVEM.L regs,(An) / regs,d16(An) / (An),regs / d16(An),regs: the registers in the order D0..D7, A0..A6 at ascending addresses, D registers in pairs. A7
/// in the mask, or (loading) the base register itself, take the generic code; so does a transfer longer than the span.
INL int movem_ea(fill_t *f, uint32_t m) {
    if (m & 0x8000) return 0;
    if (f->mv_load && f->mv_base >= 6 && f->mv_base <= 12 && (m >> 8 >> (f->mv_base - 6) & 1)) return 0;
    if (2 * popcount(m & 0xFF) + popcount(m >> 8) > (f->n << DR_SLOT_SHIFT) / 4) return 0;
    uint32_t pend = 0xFF;
    while (m) {
        uint32_t k = __builtin_ctz(m);
        m &= m - 1;
        if (k < 8) {
            if (pend == 0xFF) {
                pend = k;
                continue;
            }
            if (!f->mv_load) {
                mv_dreg(f, pend, 0);
                mv_dreg(f, k, 1);
                mv_mem(f, 0);
                mv_mem(f, 1);
            } else {
                mv_mem(f, 0);
                mv_mem(f, 1);
                mv_dreg(f, pend, 0);
                mv_dreg(f, k, 1);
            }
            pend = 0xFF;
        } else {
            if (pend != 0xFF) {
                mv_one(f, pend);
                pend = 0xFF;
            }                 /* a lone D register before it goes first */
            mv_mem(f, k - 2); /* An is r(6 + n) */
        }
    }
    if (pend != 0xFF) mv_one(f, pend);
    pad(f, span_end(f));
    return 1;
}

/* ================================================================================================================================================== */
/* one instruction                                                                                                                                      */

/// A `bl` to `t` in the span's last slot, right after what is there, then NOPs to the end of the span: the body's `bx lr` runs through them into the next
/// instruction. The same NOPs as before the `bl`, but it keeps the `bl` off a fixed address (12 mod 16 put every site in half of the Cortex-A8's branch
/// target buffer); anything that reads lr as "the next instruction" rounds it up to a slot boundary (CORE_ENTER, the svc entry).
INL void bl_body(fill_t *f, uint32_t t) {
    pad(f, span_end(f) - DR_SLOT_BYTES / 4);
    emit_br(f, t, A_BL);
    pad(f, span_end(f));
}

/// The body: a straight-line body that fits what is left of the span is copied in (ARENA->inl, no `bl`, no `bx lr`), a one-word body is copied (a
/// branch relocated, as a `bl`), anything longer is `bl`'d. The offset table names its DRSR entry.
INL void body(fill_t *f) {
    const uint32_t *b = (const uint32_t *)((uint32_t)cpu->drsr + ((uint32_t)(ARENA->ot[f->op] >> 2) << DRSR_SHIFT));
    uint32_t inl = ARENA->inl[f->op];
    if (inl) {
        int32_t k = inl - 1, left = (int32_t)(span_end(f) - f->out);
        if (k <= left) {
            while (k--) emit(f, *b++);
            return;
        }
    }
    if (b[1] != INSN(DRSR_PAD)) {
        bl_body(f, (uint32_t)b);
        return;
    }
    uint32_t w = b[0];
    if ((w & INSN(0x0FFFFFFF)) == INSN(0x012FFF1E)) {
        emit(f, A_NOP);
        return;
    } /* bx lr (any condition): falls through to the next slot */
    if ((w & INSN(0x0F000000)) != A_BCC || COND_OF(w) == 15) {
        emit(f, w);
        return;
    }            /* (a BLX is not a plain branch) */
    pad_last(f); /* a `bl` must be the span's last word */
    int32_t disp = (int32_t)(INSN(w) << 8) >> 6;
    emit(f, (w & INSN(0xF0000000)) | A_BLCC | IMM24(((uint32_t)b + disp - (uint32_t)f->out) >> 2)); /* B -> BL: the core reads its return PC from LR */
}

/// A branch to slot `th` (host): Bcc / BRA in the same line (back <= 0: backward) or linked to another line.
INL void bcc_host(fill_t *f, uint32_t th, int32_t back) {
    uint32_t disp = (th - (uint32_t)f->out - 8) >> 2 & 0x00FFFFFF;
    uint32_t d1 = IMM24(disp), d2 = IMM24(disp - 1); /* the displacement field for the first word and for the second */
    uint32_t c = f->op >> 8 & 15;
#if PJIT_TIER_T
    if (back <= 0 && c - 2 > 1) {
        /* backward: `bl<cc> pjit_d_bcount ; b<cc> target`. The bl is taken exactly when the branch is; the core counts the loop in the byte of pjit_bcount
           that the `b<cc>`'s slot hashes to, started here. HI and LS take the router (control). */
        uint32_t cond = COND(cctab[c]);
        emit_br(f, (uint32_t)pjit_d_bcount, cond | A_BLCC);
        emit(f, cond | A_BCC | d2);
        pjit_bcount[((uint32_t)(f->out - 1) >> DR_SLOT_SHIFT) & 0xFFF] = TIER_K - 1;
    } else
#endif
        if (c == 2) {
        emit(f, INSN(0x2A000000));
        emit(f, INSN(0x1A000000) | d2);
    } /* HI = !C && !Z: bcs over the next word, bne target */
    else if (c == 3) {
        emit(f, INSN(0x2A000000) | d1);
        emit(f, INSN(0x0A000000) | d2);
    } /* LS = C || Z: bcs target, beq target */
    else {
        emit(f, COND(cctab[c]) | A_BCC | d1);
        emit(f, A_NOP);
    }
    if (!(f->op & 0xFF)) f->gp += 2; /* the .W form's extension word */
}

/// Everything but control flow to a known address: the prefix, the leader and the body, or a MOVEM in the slots.
INL void generic(fill_t *f) {
    uint32_t op = f->op;
    /* MOVEM.L regs,(An) / regs,d16(An) / (An),regs / d16(An),regs with a few registers: the transfer in the slots */
    if ((op & 0xFB00) == 0x4800 && ((op & 0xF8) == 0xD0 || (op & 0xF8) == 0xE8)) {
        int32_t d = 0;
        if ((op & 0xF8) == 0xE8) d = guest16s(f->gp + 2);
        if ((uint32_t)(d + 4000) <= 8000) { /* (the offsets must fit the LDR / STR immediate) */
            f->mv_off = d;
            f->mv_load = op >> 10 & 1;
            f->mv_base = (op & 7) == 7 ? 13 : (op & 7) + 6; /* A0-A6 are r6-r12, A7 is the stack pointer */
            if (movem_ea(f, guest16(f->gp))) {              /* the mask: D0 = bit 0 ... A7 = bit 15 (these modes are not reversed) */
                f->gp += (op & 0x38) == 0x28 ? 4 : 2;
                return;
            }
        }
    }
    /* MOVEM.L regs,-(A7) / MOVEM.L (A7)+,regs: a few registers in the slots; a mask over D2-D7/A2-A6 a `bl` straight to that mask's routine in
       ARENA->movem (the routine's own alignment guard hands a half-aligned stack on to the generic code) */
    if (op == 0x48E7 || op == 0x4CDF) {
        int restore = op == 0x4CDF;
        uint32_t m = guest16(f->gp);
        if (!restore) m = __rbit(m) >> 16; /* -(An) masks are reversed: back to D0..A7 order */
        if (movem_inline(f, m, restore)) {
            f->gp += 2;
            return;
        }
        if (!(m & ~0x7CFCu)) {
            uint32_t packed = (m & 0xFC) >> 2 | (m & 0x7C00) >> 10 << 6;
            pad_last(f);
            emit_br(f, (uint32_t)ARENA->movem[restore][packed], A_BL);
            f->gp += 2;
            return;
        }
    }
    /* the prefix: source -> r1, destination -> r2 */
    f->fold = 0;
    uint32_t src = f->ext >> 4, dst = f->ext & 15;
    if (src && !try_fold(f, 1, src)) emit_ea(f, src, 1);
    if (dst && !try_fold(f, 2, dst)) emit_ea(f, dst, 2);

    const uint32_t *dt = &ARENA->dt[op * 4];
    uint32_t form = ARENA->form[op];
    if (form & 0x80) {
        /* a (d8,PC,Xn) whose address leaves no room for own words: the DT entry runs the whole sequence, so the slot calls it, or (bit 6) copies its first
           word, the entry being that word and `bx lr`; (bit 5) the slot is the body alone (JMP, JSR) */
        if (form & 0x20) body(f);
        else if (form & 0x40)
            emit(f, dt[0]);
        else
            bl_body(f, (uint32_t)dt);
        return;
    }
    if (form) {
        /* a split entry: the opcode's own words from the DT, verbatim, then the routine it shares with its family */
        emit(f, f->fold ? f->fold : dt[0]);
        for (uint32_t i = 1; i < form; i++) emit(f, dt[i]);
        body(f);
        return;
    }
    /* the leader: DT word 0, verbatim. An svc leader goes at the start of the instruction's last slot (the exception code takes the slot's guest word + 2
       as the end of the instruction); any other follows the prefix. */
    uint32_t w = dt[0];
    if ((w & INSN(0x0F000000)) == INSN(0x0F000000)) pad(f, f->start + ((f->n - 1) << DR_SLOT_SHIFT) / 4);
    emit(f, f->fold ? f->fold : w);
    /* JSR (An) / JSR d16(An): the return address is known now, so the span is `<prefix> ; <leader: r1 = the target> ; movw r0 ; movt r0 ; bl pjit_jsr_ind`,
       the `bl` its last word (lr = the next instruction exactly). The core pushes, records the call and falls into the router. */
    if ((op & ~7u) == 0x4E90 || (op & ~7u) == 0x4EA8) {
        uint32_t *ret = span_end(f);
        if ((uint32_t)ret - (uint32_t)f->out >= 12) {
            pad(f, ret - 3);
            const32(f, 0, f->gp);
            emit_br(f, (uint32_t)pjit_jsr_ind, A_BL);
            return;
        }
    }
    body(f);
}

enum { CT_GENERIC, CT_DONE, CT_STOP };

/// Calls, jumps and branches: CT_DONE if the instruction was translated here, CT_GENERIC if it is the generic code's, CT_STOP to end the fill.
INL uint32_t control(fill_t *f) {
    uint32_t op = f->op, t, x;
    /* JSR / JMP abs.W / abs.L and BSR.W to an address that can be linked: `push the return address ; b target` (a call) or `b target`, a direct branch
       instead of the router's indirect one. (BSR.B goes through its core, pjit_d_bsr: the linked form does not fit its two words.) */
    if (op == 0x4EB8 || op == 0x4EF8) {
        t = guest16s(f->gp);
        x = 2;
    } else if (op == 0x4EB9 || op == 0x4EF9) {
        t = guest16(f->gp) << 16 | guest16(f->gp + 2);
        x = 4;
    } else if (op == 0x6100) {
        t = f->gp + guest16s(f->gp);
        x = 2;
    } else if (op == 0x4E75) {
        /* RTS: the leader (pop the guest return address), then the shadow-stack return */
        emit(f, ARENA->dt[op * 4]);
        emit_br(f, (uint32_t)pjit_rts_fast, A_B);
        return CT_DONE;
    } else
        goto bcc;
    uint32_t h = link(f, t);
    if (h == LINK_STOP) return CT_STOP;
    if (h) {
        if ((op >> 8) == 0x61 || !(op & 0x40)) {
            /* a call: push the return address (this instruction's end), then the jump as a real `bl` that is the span's last word: the hardware return
               stack holds the next instruction, which is where pjit_rts_fast (a lookup by the popped guest address, ending in `bx lr`) goes, so the
               return predicts */
            const32(f, 0, f->gp + x);
            emit(f, A_PUSH_R0);
            pad_last(f);
            emit_br(f, h, A_BL);
        } else
            emit_br(f, h, A_B);
        f->gp += x;
        return CT_DONE;
    }
bcc:
    /* a Bcc / BRA to a slot of this same line: a plain ARM branch to that slot. The line's tag is already claimed, and a slot not yet translated is a
       `bl pjit_fill`, so there is no router, no flag parking and no PC recovery; a taken loop costs one branch. To another line: a link, or the router. */
    if ((op & 0xF000) != 0x6000 || (op & 0x0F00) == 0x0100) return CT_GENERIC; /* not a Bcc / BRA; a BSR pushes a return address */
    int32_t d = (int8_t)op;
    if (!(op & 0xFF)) d = guest16s(f->gp);
    t = f->gp + d;                /* the displacement is from the PC + 2 */
    if (t & 1) return CT_GENERIC; /* odd: the router raises the address error */
    uint32_t here = f->gp - 2, th;
    int32_t back;
    if ((here ^ t) >> DR_CL_SHIFT) {
        th = link(f, t);
        if (th == LINK_STOP) return CT_STOP;
        if (!th) return CT_GENERIC;
        back = 1;
    } else {
        back = (int32_t)(t - here);
        th = (uint32_t)f->out + (back << DR_G2H_SHIFT);
        cle_validate(th, 1);
    }
#if PJIT_TIER_T
    uint32_t c = op >> 8 & 15;
    if (back <= 0 && c - 2 <= 1) return CT_GENERIC; /* a backward HI / LS: the router */
#endif
    bcc_host(f, th, back);
    return CT_DONE;
}

/// Where an instruction's code ran past its span: the words past it become cold `bl pjit_fill` again, the instruction is interpreted (`svc #VEC_INTERP` in
/// its first slot), and the cache is flushed at the router's next entry (the spill may have reached a valid CLE). Never expected: every layout the
/// generator makes, and each of the fill's own, fits its span.
static void __attribute__((noinline)) overflow(uint32_t *end, uint32_t *out, uint32_t *start, uint32_t op) {
    for (uint32_t *p = end; p < out; p++) *p = branch(p, (uint32_t)pjit_fill, A_BL);
    flush((uint32_t)end, (uint32_t)out);
    cpu->flush_req = 1;
    *start = INSN(0xEF000000 | VEC_INTERP);
    pjit_place.interp++;
    pjit_place.op = op;
}

/// Translates from the cold word `h` to the end of its CLE. Returns h to run it, or the guest address of h | 1 when its instruction could not be
/// translated (the interpreter takes it).
INL uint32_t fill(uint32_t *h) {
    fill_t fs, *f = &fs;
    f->claimed = 0;
    uint32_t next = ((uint32_t)h + CLE_HBYTES) & ~(CLE_HBYTES - 1);    /* the fill may fall through into the next CLE, or the entered instruction spill */
    if (!((next ^ (uint32_t)h) >> DR_HL_SHIFT)) cle_validate(next, 0); /* (unless it is the next line's; flushed with the rest) */
    uint32_t off = (uint32_t)h - CACHE;
    f->gp = f->g0 = ((off >> DR_G2H_SHIFT) | (uint32_t)cpu->tags[off >> DR_HL_SHIFT] << DR_TAG_SHIFT) & ~1u;
    uint32_t *exact = (uint32_t *)cpu->codeexact;
    uint32_t x;
    if (exact && (x = xlat(f->g0)) != 0) {
        /* write detection: this 16-byte group (and the next: the entered instruction may spill into it) now holds translated code */
        uint32_t at = (x - 1) << 20 | (f->g0 & 0xFFFFF);
        uint32_t *w = &exact[at >> 9], bit = at >> 4 & 31;
        w[0] |= 3u << bit;
        if (bit == 31) w[1] |= 1;
    }
    uint32_t si = off >> DR_SLOT_SHIFT & DR_SLOT_MASK; /* the slot's index in its line */
    uint32_t end = (si | 7) + 1;                       /* the end of its CLE */
    int done = 0;
    f->out = h;
    f->op = 0;
    for (;;) {
        /* nothing is translated after an unconditional transfer (RTS, RTE, RTR, JMP, BRA): what follows is padding, data, or the next routine, and decoding
           it from here would be out of step with its real instruction boundaries (`rts ; 0000 ; link a5,...`: the 0000 is an ORI.B #imm,D0 that swallows
           the LINK as its immediate). Those slots stay cold: a jump to them translates from there. (Bcc / DBcc / JSR / BSR continue.) */
        uint32_t op = f->op;
        if ((op - 0x4E73 <= 4 && (op & 1)) || (op & ~0x3Fu) == 0x4EC0 || op >> 8 == 0x60) break; /* RTE / RTS / RTR, JMP, BRA */
        if (si >= end || si >= DR_SLOT_MASK) break;                                              /* past this CLE; the last slot of a line is never written */
        f->op = op = guest16(f->gp);
        f->gp += 2;
        f->ext = ARENA->ext[op];
        f->n = lentab[f->ext];
        if (si + f->n > DR_SLOT_MASK) break; /* it would run into the last slot */
        /* only the instruction that was entered may spill into the next CLE: anything else is read-ahead (padding after an RTS, data), and its
           extension words would overwrite the slot of a real instruction there */
        if (si + f->n > end && f->out != h) break;
        f->start = f->out;
        if (f->out == h) done = 1;
        uint32_t r = control(f);
        if (r == CT_STOP) {
            f->out = f->start;
            break;
        } /* (nothing of this instruction has been written: its slots are still cold) */
        if (r == CT_GENERIC) generic(f);
        uint32_t *e = span_end(f);
        if (f->out > e) {
            overflow(e, f->out, f->start, op);
            f->out = f->start + 1;
        } else
            pjit_place.fit++;
        pad(f, e);
#ifdef FILLSTAT
        uint32_t words = 0;
        for (uint32_t *p = f->start; p < f->out; p++) words += *p != A_NOP;
        pjit_fillstat[f->n > 5 ? 5 : f->n][words > 31 ? 31 : words]++;
#endif
        si += f->n;
    }
    /* the entry's CLE, from its first word (the router may have made it valid without flushing it), the next one if it is in this line, and anything
       written past them: one flush for all */
    uint32_t c0 = (uint32_t)h & ~(CLE_HBYTES - 1), c1 = c0 + CLE_HBYTES;
    if (!((c1 ^ c0) >> DR_HL_SHIFT)) c1 += CLE_HBYTES;
    if (c1 < (uint32_t)f->out) c1 = (uint32_t)f->out;
    flush(c0, c1);
    return done ? (uint32_t)h : f->g0 | 1;
}

/// The fill's way in from runtime_dr.s, on the private stack; it leaves through pjit_fill_done, which unparks the guest (so nothing here is saved for a
/// caller). how: 0 a cold word at host address a was entered; 1 the router found a's CLE not valid yet;
/// 2 the router found guest address a's line holding another address's code, or none: claim it first.
void __attribute__((noreturn)) pjit_fill_c(uint32_t a, uint32_t how) {
    if (how == 2) {
        claim_line(line_of(a), a >> DR_TAG_SHIFT);
        a = slot_of(a);
    }
    if (how) cle_validate(a, 0);
    pjit_fill_done(fill((uint32_t *)a));
}
