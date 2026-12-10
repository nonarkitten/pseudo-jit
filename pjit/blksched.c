/// @file blksched.c
/// @brief The block translator's instruction scheduler and register allocator (blksched.h).
///
/// Six passes over a run of n words (4 <= n <= 64):
///   A  decode every word (its register fields, the flags it reads and writes, its memory class, unit and latency) and rename: r0-r3 are virtual, every
///      definition is a new value; the other registers, the flags N Z C V G and the memory classes are resources
///   B  dependences: for each earlier word, read-after-write (the producer's latency), write-after-write (1), write-after-read (0)
///   C  priority: the longest latency-weighted path to the end
///   D  list scheduling for a dual-issue in-order core: per cycle up to two ready words, one load / store, the highest priority first
///   E  linear-scan allocation of r0-r3 to the values in the new order (a value keeps its original register when it can)
///   F  the words rewritten in the new order
/// Guest-memory loads stay in order with every other guest access (device registers). r4 and up are never renamed; a word that reads or writes pc is refused.
/// The passes work on the instructions themselves (INSN of each word read, and of each word written back: insn.h).
#include "blksched.h"
#include "blksched_tab.h"
#include "insn.h"

/* The info word of a decoded instruction (tools/gen/schedtab.py): bits 15:0 four register fields of 4 bits (1:0 kind: 1 read, 2 written, 3 both; 3:2 where
   the register number sits: 0, 8, 12 or 16), 18:16 the flag class, 20:19 the unit, 21 a load, 22 a store, 25:23 the latency. */
#define F_READ  1u
#define F_WRITE 2u
#define F_RN    (F_READ | 3u << 2)  /* read, bits 19:16 */
#define F_RD    (F_WRITE | 2u << 2) /* written, bits 15:12 */
#define F_RM    (F_READ | 0u << 2)  /* read, bits 3:0 */
#define F_RS    (F_READ | 1u << 2)  /* read, bits 11:8 */
#define I_LOAD  0x00200000u

enum { FC_NONE, FC_DP, FC_MUL, FC_GE, FC_SEL, FC_MRS, FC_MSR };
enum { FL_N = 1, FL_Z = 2, FL_C = 4, FL_V = 8, FL_G = 16, FL_NZCV = 15 };
enum { M_OTHER = 1u << 8, M_GUEST = 1u << 9, M_CPU = 0x1FFu }; /* memory classes: bits 0-7 the D register slot k */

static inline uint32_t field_kind(uint32_t info, int j) {
    return info >> (4 * j) & 3;
}
static inline uint32_t field_shift(uint32_t info, int j) {
    uint32_t i = info >> (4 * j + 2) & 3;
    return i ? 4 * i + 4 : 0;
}

/// A load or store: Rd (read by a store, written by a load), Rn (written too with write-back) and, when `rm`, a register offset.
static uint32_t decode_ldst(uint32_t w, int rm) {
    int load = w >> 20 & 1, wb = (w >> 21 & 1) | !(w >> 24 & 1);
    uint32_t f = (load ? F_WRITE : F_READ) | 2u << 2;
    f |= (uint32_t)(F_READ | (wb ? F_WRITE : 0) | 3u << 2) << 4;
    if (rm) f |= F_RM << 8;
    return (load ? I_LDBASE : I_STBASE) | f;
}

/// Data processing: Rn unless MOV / MVN, Rd unless TST / TEQ / CMP / CMN, Rm and Rs for a register operand.
static uint32_t decode_dp(uint32_t w) {
    uint32_t opc = w >> 21 & 15, f = 0, sh = 0;
    if (opc != 13 && opc != 15) {
        f |= F_RN << sh;
        sh += 4;
    }
    if (opc - 8 > 3) {
        f |= F_RD << sh;
        sh += 4;
    }
    if (!(w & 0x02000000)) {
        f |= F_RM << sh;
        sh += 4;
        if (w & 0x10) f |= F_RS << sh;
    }
    return I_DPBASE | f;
}

/// The info word of an ARM word, 0 for an encoding the scheduler does not know.
static uint32_t decode(uint32_t w) {
    if (w >> 28 == 15) return 0;
    for (const uint32_t (*p)[3] = sched_pat; (*p)[0]; p++)
        if ((w & (*p)[0]) == (*p)[1]) return (*p)[2];
    switch (w >> 25 & 7) {
    case 0:
        if ((w & 0x0FC000F0) == 0x90) return (w & 0x00200000) ? I_MUL4 : I_MUL3;
        if ((w & 0x90) == 0x90) return (w & 0x60) ? decode_ldst(w, !(w >> 22 & 1)) : 0; // ldrh / ldrsb / ldrsh / strh; anything else here is not ours
        if ((w >> 21 & 15) == 6 && !(w & 0x0FF0) && (w >> 16 & 15) == (w >> 12 & 15) && (w >> 16 & 15) == (w & 15)) return I_IDIOM; // sbc rX, rX, rX
        if ((w & 0x0F900000) == 0x01000000) return 0; // the miscellaneous group the table did not take
        return decode_dp(w);
    case 1:
        if ((w & 0x0F900000) == 0x03000000 && !(w & 0x00100000)) return 0; // (movw / movt were in the table)
        return decode_dp(w);
    case 2:
        return decode_ldst(w, 0);
    case 3:
        return (w & 0x10) ? 0 : decode_ldst(w, 1); // a register-controlled shift is not a load / store
    default:
        return 0;
    }
}

/// The flags a word reads and writes; returns 0 if it touches them in a way the scheduler does not model. A conditional word reads what it writes, and a
/// flag that may be written (the shifter's carry) is read too.
static int flags(uint32_t w, uint32_t info, uint32_t *reads, uint32_t *writes) {
    uint32_t r = sched_cond_reads[w >> 28], wr = 0, opc = w >> 21 & 15, mask = w >> 16 & 15;
    switch (info >> 16 & 7) {
    case FC_NONE:
        *reads = r;
        *writes = 0;
        return 1;
    case FC_DP:
        if (opc - 5 <= 2) r |= FL_C;                                              // adc sbc rsc
        if (!(w & 0x0E000000) && (w & 0xF0) == 0x60 && !(w >> 7 & 31)) r |= FL_C; // rrx
        if (w & 0x00100000) {
            if (0x0CFC >> opc & 1) wr = FL_NZCV; // the arithmetic opcodes write all four
            else {
                wr = FL_N | FL_Z | FL_C;
                r |= FL_C;
            } // the logical ones N, Z and maybe C
        }
        break;
    case FC_MUL:
        if (w & 0x00100000) {
            wr = FL_N | FL_Z | FL_C;
            r |= FL_C;
        }
        break;
    case FC_GE:
        wr = FL_G;
        break;
    case FC_SEL:
        r |= FL_G;
        break;
    case FC_MRS:
        r = FL_NZCV | FL_G;
        break;
    case FC_MSR:
        if ((w & 0x00400000) || (mask & 3)) return 0;
        if (mask & 8) wr |= FL_NZCV;
        if (mask & 4) wr |= FL_G;
        break;
    default:
        return 0;
    }
    if (w >> 28 < 14) r |= wr;
    *reads = r;
    *writes = wr;
    return 1;
}

/// The memory classes a load or store reads and writes: an r5-based access with a constant offset is its D register slot or other cpu state, any other
/// r5-based one may be any of the cpu state, everything else is guest memory.
static void mem(uint32_t w, uint32_t info, uint32_t d0, uint32_t *reads, uint32_t *writes) {
    uint32_t res = M_GUEST;
    if ((w >> 16 & 15) == 5) {
        uint32_t k = w >> 25 & 7, off = 0;
        int known = 1;
        if (k == 2) off = w & 0xFFF;
        else if (k == 0 && (w & 0x00400000))
            off = (w & 15) | (w >> 4 & 0xF0);
        else
            known = 0;
        if (!known || !(w & 0x01000000) || (w & 0x00200000)) res = M_CPU; // a register offset or write-back: any of it
        else {
            if (!(w & 0x00800000)) off = -off;
            off -= d0;
            res = off < 32 ? 1u << (off >> 2) : M_OTHER;
        }
    }
    if (info & I_LOAD) {
        *reads = res;
        *writes = res == M_GUEST ? res : 0;
    } // a guest load is ordered like a store against everything guest
    else {
        *reads = 0;
        *writes = res;
    }
}

static inline void setbit(uint32_t *a, uint32_t *b, uint32_t v) {
    if (v < 32) *a |= 1u << v;
    else
        *b |= 1u << (v - 32);
}
static inline void setvid(uint32_t *vids, int j, uint32_t v) {
    *vids = (*vids & ~(0xFFu << (8 * j))) | v << (8 * j);
}

uint32_t blk_sched(uint32_t *start, uint32_t *end, sched_ws_t *s, uint32_t d0) {
    uint32_t n = end - start, nv = 0;
    if (n < 4 || n > SCHED_MAX) return 0;

    // ---- A: decode and rename ----
    for (int r = 0; r < 4; r++) s->cur[r] = 0xFF;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t w = INSN(start[i]), info = decode(w), vids = ~0u, rd, wr;
        if (!info) return 0;
        s->word[i] = w;
        s->info[i] = info;
        sched_node_t *nd = &s->node[i];
        nd->ra = nd->rb = nd->ro = nd->wa = nd->wb = nd->wo = 0;
        for (int r = 0; r < 4; r++) s->newv[r] = 0xFF;
        uint32_t cond = w >> 28 < 14;
        for (int j = 0; j < 4; j++) { // reads: r0-r3 name their current value, the others are resources
            uint32_t kind = field_kind(info, j), reg = w >> field_shift(info, j) & 15;
            if (!(kind & F_READ)) continue;
            if (reg == 15) return 0;
            if (reg >= 4) {
                nd->ro |= 1u << (reg - 4);
                continue;
            }
            uint32_t v = s->cur[reg];
            if (v == 0xFF) return 0;
            setvid(&vids, j, v);
            setbit(&nd->ra, &nd->rb, v);
        }
        for (int j = 0; j < 4; j++) { // writes: a new value, or the same one when conditional or also read
            uint32_t kind = field_kind(info, j), reg = w >> field_shift(info, j) & 15, v;
            if (!(kind & F_WRITE)) continue;
            if (reg == 15) return 0;
            if (reg >= 4) {
                nd->wo |= 1u << (reg - 4);
                continue;
            }
            if ((kind | cond) & 1) {
                v = s->cur[reg];
                if (v == 0xFF) return 0;
                setbit(&nd->wa, &nd->wb, v);
                setbit(&nd->ra, &nd->rb, v);
            } else {
                v = s->newv[reg];
                if (v == 0xFF) {
                    if (nv >= SCHED_MAX) return 0;
                    v = nv++;
                    s->newv[reg] = v;
                    s->vorig[v] = reg;
                }
                setbit(&nd->wa, &nd->wb, v);
            }
            setvid(&vids, j, v);
        }
        for (int r = 0; r < 4; r++)
            if (s->newv[r] != 0xFF) s->cur[r] = s->newv[r];
        s->vids[i] = vids;
        if (!flags(w, info, &rd, &wr)) return 0;
        nd->ro |= rd << 12;
        nd->wo |= wr << 12;
        nd->unit = info >> 19 & 3;
        if (nd->unit == 1) {
            mem(w, info, d0, &rd, &wr);
            nd->ro |= rd << 17;
            nd->wo |= wr << 17;
        }
        nd->lat = info >> 23 & 7;
    }

    // ---- B: dependences ----
    for (uint32_t i = 0; i < n; i++) {
        const sched_node_t *ni = &s->node[i];
        uint32_t preds = 0;
        for (uint32_t j = 0; j < i; j++) {
            const sched_node_t *nj = &s->node[j];
            uint32_t war = (nj->ra & ni->wa) | (nj->rb & ni->wb) | (nj->ro & ni->wo);
            uint32_t raw = (nj->wa & ni->ra) | (nj->wb & ni->rb) | (nj->wo & ni->ro);
            uint32_t waw = (nj->wa & ni->wa) | (nj->wb & ni->wb) | (nj->wo & ni->wo);
            uint32_t e = 0;
            if (war | raw | waw) {
                e = waw ? 2 : 1;
                if (raw && nj->lat + 1 > e) e = nj->lat + 1;
                preds++;
            }
            s->dep[i][j] = e;
        }
        s->npred[i] = preds;
    }

    // ---- C: priorities ----
    for (int k = n - 1; k >= 0; k--) {
        uint32_t lat = s->node[k].lat, best = lat;
        for (uint32_t m = k + 1; m < n; m++)
            if (s->dep[m][k] && s->prio[m] + lat > best) best = s->prio[m] + lat;
        s->prio[k] = best;
    }

    // ---- D: list scheduling ----
    for (uint32_t i = 0; i < n; i++) {
        s->issued[i] = 0;
        s->ready[i] = 0;
    }
    for (uint32_t cycle = 0, placed = 0; placed < n; cycle++) {
        if (cycle > 5 * n) return 0; // a guard against a stuck schedule
        int ls = 0;
        for (int in_cycle = 0; in_cycle < 2; in_cycle++) {
            int best = -1;
            uint32_t bp = 0;
            for (uint32_t c = 0; c < n; c++) {
                if (s->issued[c] || s->npred[c] || s->ready[c] > cycle) continue;
                if (s->node[c].unit == 1 && ls) continue;
                if (best >= 0 && s->prio[c] <= bp) continue;
                best = c;
                bp = s->prio[c];
            }
            if (best < 0) break;
            s->issued[best] = 1;
            s->order[placed++] = best;
            if (s->node[best].unit == 1) ls = 1;
            for (uint32_t c = best + 1; c < n; c++) {
                uint32_t e = s->dep[c][best];
                if (!e) continue;
                s->npred[c]--;
                if (e - 1 + cycle > s->ready[c]) s->ready[c] = e - 1 + cycle;
            }
        }
    }

    // ---- E: registers for the values in the new order ----
    for (uint32_t v = 0; v < nv; v++) s->vfirst[v] = s->vassign[v] = 0xFF;
    for (uint32_t p = 0; p < n; p++) {
        uint32_t vids = s->vids[s->order[p]];
        for (int j = 0; j < 4; j++) {
            uint32_t v = vids >> (8 * j) & 0xFF;
            if (v == 0xFF) continue;
            if (s->vfirst[v] == 0xFF) s->vfirst[v] = p;
            s->vlast[v] = p;
        }
    }
    uint32_t free = 0xF;
    for (uint32_t p = 0; p < n; p++) {
        uint32_t vids = s->vids[s->order[p]];
        for (int j = 0; j < 4; j++) {
            uint32_t v = vids >> (8 * j) & 0xFF;
            if (v == 0xFF || s->vfirst[v] != p || s->vassign[v] != 0xFF) continue; // not its first position, or the same value in two fields of this word
            for (uint32_t x = 0; x < nv; x++) {                                    // values whose last use is not after this position give their register back
                uint32_t a = s->vassign[x];
                if (a >= 4 || s->vlast[x] > p) continue;             // not assigned yet (0xFF), given back already (0x10 | reg), or still live
                if (s->vlast[x] == p && s->vfirst[x] >= p) continue; // a value defined by this very word stays (two results must not share a register)
                free |= 1u << a;
                s->vassign[x] = a | 0x10;
            }
            if (!free) return 0; // more than four values live at once
            uint32_t r = s->vorig[v];
            if (!(free & 1u << r)) r = __builtin_ctz(free);
            free &= ~(1u << r);
            s->vassign[v] = r;
        }
    }

    // ---- F: the words rewritten in the new order ----
    for (uint32_t p = 0; p < n; p++) {
        uint32_t k = s->order[p], w = s->word[k], info = s->info[k], vids = s->vids[k];
        for (int j = 0; j < 4; j++) {
            uint32_t v = vids >> (8 * j) & 0xFF;
            if (v == 0xFF) continue;
            uint32_t sh = field_shift(info, j);
            w = (w & ~(15u << sh)) | (s->vassign[v] & 3u) << sh;
        }
        s->out[p] = w;
    }
    for (uint32_t p = 0; p < n; p++) start[p] = INSN(s->out[p]);
    return 1;
}
