/// @file bcache.c
/// @brief The block cache: tag lookup over a bump-allocated, segmented code ring, with chaining links. The design is in bcache.h and
///        docs/design/BLOCK_RUNTIME.md.
///
/// Runs in the block router's private world (blk.s: its own stack, the guest's flags parked, E=LE) and in the tests.
#include "bcache.h"
#include "armv7.h"
#include "insn.h"

#ifndef PJIT_BC_ALIGN
#define PJIT_BC_ALIGN 16 /* blocks start on this boundary (16 to 64: the branch target buffer is indexed by fetch block, so layout moves timings 5-10%) */
#endif

#define OP_B      INSN(0xEA000000u)
#define OP_BL     INSN(0xEB000000u)
#define MOV_LR_PC INSN(0xE1A0E00Fu)

/* A link record: the stub's ring offset / 4 in bits 23:0, its type in 25:24, whether it has a site in 26, and in 31:27 the epoch of the stub's own segment
   when it was linked (a record whose stub segment has been entered since names code that is gone). */
#define REC_OFF  0x00FFFFFFu
#define REC_SITE 0x04000000u

typedef struct {
    uint32_t guest, seq;
} bc_tag_t;

static inline bc_tag_t *set_of(const bcache_t *bc, uint32_t guest) {
    return (bc_tag_t *)bc->tags + BC_WAYS * ((guest >> 1) & bc->set_mask);
}
static inline uint32_t *list_of(const bcache_t *bc, uint32_t seg) {
    return (uint32_t *)(bc->links + (seg << bc->list_shift));
}
static inline uint8_t *epochs(const bcache_t *bc) {
    return (uint8_t *)bc->epochs;
}
static inline uint32_t seg_bytes(const bcache_t *bc) {
    return 1u << bc->seg_shift;
}

/// The branch word `op` (B or BL, or any condition: only bits 31:24 are kept) at `from` to `to`.
static inline uint32_t branch(uint32_t op, uint32_t from, uint32_t to) {
    return (op & INSN(0xFF000000u)) | IMM24((to - from - 8) >> 2);
}

/// Patch the code word at `at`; it reaches instruction fetch at the next sync_end.
static inline void patch(uint32_t at, uint32_t word) {
    *(uint32_t *)at = word;
    dccmvau(at);
    icimvau(at);
}
static inline void sync_end(void) {
    dsb();
    bpiall();
    dsb();
    isb();
}

/// Where a stub's site word is: a call stub's patched word is its third and the site follows it; any other stub's site is its fourth word.
static inline uint32_t site_of(uint32_t stub, uint32_t type) {
    return ((uint32_t *)stub)[(type & 3) == 1 ? 1 : 3];
}

uint32_t bc_lookup(bcache_t *bc, uint32_t guest) {
    const bc_tag_t *set = set_of(bc, guest);
    uint32_t hw = bc->hw, mask = bc->mask;
#pragma GCC unroll 4
    for (int w = 0; w < BC_WAYS; w++)
        if (set[w].guest == guest && hw - set[w].seq <= mask) // live: hw is the last byte of the segment being written
            return bc->ring + (set[w].seq & mask);
    return 0;
}

/// The segment in ring slot `slot` has just been entered, so its old blocks are dead: every stub that still points into it is put back, its list is
/// emptied, its epoch counted (stubs inside it now fail the epoch test), and the hook is called.
static void turnover(bcache_t *bc, uint32_t slot) {
    uint8_t *ep = epochs(bc);
    ep[slot]++;
    uint32_t *list = list_of(bc, slot), n = list[0];
    list[0] = 0;
    for (uint32_t i = 1; i <= n; i++) {
        uint32_t rec = list[i], off = (rec & REC_OFF) << 2, type = (rec >> 24) & 3;
        if ((ep[off >> bc->seg_shift] ^ (rec >> 27)) & 31) continue; // the stub's block is gone: nothing to put back, nothing to write into
        uint32_t stub = bc->ring + off;
        patch(stub, type == 0 ? MOV_LR_PC : branch(OP_BL, stub, type == 1 ? bc->h_call : type == 3 ? bc->h_gcall : bc->h_exit));
        uint32_t site = (rec & REC_SITE) ? site_of(stub, type) : 0;
        if (site) patch(site, branch(*(uint32_t *)site, site, type == 1 ? stub - 8 : stub)); // the site goes back to the stub (a call stub's first word)
    }
    if (n) sync_end();
    if (bc->hook) ((void (*)(bcache_t *))bc->hook)(bc);
}

/// Writing restarts at the start of the segment whose last byte is `hw`; every block is dead, so every link list is emptied.
static void restart(bcache_t *bc, uint32_t hw) {
    bc->hw = hw;
    bc->cursor = hw - (seg_bytes(bc) - 1);
    for (uint32_t s = 0; s <= bc->mask >> bc->seg_shift; s++) list_of(bc, s)[0] = 0;
    turnover(bc, (bc->cursor & bc->mask) >> bc->seg_shift);
}

/// Past the 32-bit horizon: the tags are cleared and the hw to restart at is one segment into 2 * ring_bytes.
static uint32_t reset_hw(bcache_t *bc) {
    bc_tag_t *t = (bc_tag_t *)bc->tags;
    for (uint32_t i = 0; i < (bc->set_mask + 1) * BC_WAYS; i++) t[i] = (bc_tag_t){0, 0};
    return 2 * (bc->mask + 1) + seg_bytes(bc) - 1;
}

uint32_t bc_reserve(bcache_t *bc, uint32_t max) {
    uint32_t seg = seg_bytes(bc);
    if (max > seg) return 0;
    if (bc->cursor + max - 1 > bc->hw) { // it does not end inside the current segment: the next one's start
        uint32_t next = bc->hw + 1;      // (the cursor may sit there already: commit does not enter it)
        if (next >= BC_HORIZON) restart(bc, reset_hw(bc));
        else {
            bc->cursor = next;
            bc->hw = next + seg - 1;
            turnover(bc, (next & bc->mask) >> bc->seg_shift);
        }
    }
    return bc->ring + (bc->cursor & bc->mask);
}

uint32_t bc_commit(bcache_t *bc, uint32_t guest, uint32_t used) {
    uint32_t seq = bc->cursor;
    bc->cursor = seq + ((used + PJIT_BC_ALIGN - 1) & ~(PJIT_BC_ALIGN - 1u));
    bc_tag_t *set = set_of(bc, guest), *victim = set; // the way that holds this guest address already, else the oldest (dead ways are the oldest)
    uint32_t oldest = 0;
    for (int w = 0; w < BC_WAYS; w++) {
        uint32_t age = set[w].guest == guest ? ~0u : bc->hw - set[w].seq;
        if (age > oldest) {
            oldest = age;
            victim = &set[w];
        }
    }
    victim->guest = guest;
    victim->seq = seq;
    return bc->ring + (seq & bc->mask);
}

uint32_t bc_link(bcache_t *bc, uint32_t stub, uint32_t type, uint32_t target) {
    uint32_t *list = list_of(bc, (target - bc->ring) >> bc->seg_shift), n = list[0];
    if (n >= bc->lmax) return 0;
    uint32_t off = stub - bc->ring;
    uint32_t rec = off >> 2 | (type & 3) << 24 | ((type & 4) ? REC_SITE : 0) | (uint32_t)(epochs(bc)[off >> bc->seg_shift] & 31) << 27;
    uint32_t i = 1;
    while (i <= n && list[i] != rec) i++; // the record may exist already (a stub unlinked by the interrupt latch and linked again)
    if (i > n) {
        list[0] = n + 1;
        list[n + 1] = rec;
    }
    patch(stub, branch(OP_B, stub, target)); // (a linked call stub is a plain b too: the caller's bl already pushed the return address)
    uint32_t site = (type & 4) ? site_of(stub, type) : 0;
    if (site) patch(site, branch(*(uint32_t *)site, site, target)); // the branch that goes to the stub is aimed at the target too
    sync_end();
    return 1;
}

void bc_flush(bcache_t *bc) {
    uint32_t hw = bc->hw + bc->mask + 1; // hw a whole ring ahead: every block dies at once
    restart(bc, hw < BC_HORIZON ? hw : reset_hw(bc));
}
