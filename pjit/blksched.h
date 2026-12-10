/// @file blksched.h
/// @brief The block translator's instruction scheduler and register allocator (pjit/blksched.c).
///
/// blk_sched reorders a run of plain ARM words that the block translator (blktrans.c) has just emitted, for the Cortex-A8's dual issue, and renames their
/// scratch registers r0-r3 in place. The run keeps its length, so branch sites and stubs around it are untouched. It is a port of tools/study/blocksched.py and
/// tools/gen/regalloc.py, and tools/gen/schedtab.py is the bit-exact Python mirror of its word decoder (which writes blksched_tab.h).
#ifndef PJIT_BLKSCHED_H
#define PJIT_BLKSCHED_H
#include <stdint.h>

#define SCHED_MAX 64 /* the longest run scheduled; a shorter one than 4 words is left alone */

/// One word of the run: what it reads and writes. A and B are bit sets of values (0-31, 32-63); O is the other resources: bits 0-11 r4-r15, 12-16 the flags
/// N Z C V G (GE), 17-26 memory (17-24 the D register slot k, 25 other cpu state, 26 guest memory).
typedef struct {
    uint32_t ra, rb, ro; /* read */
    uint32_t wa, wb, wo; /* written */
    uint32_t lat;        /* cycles until a consumer may issue */
    uint32_t unit;       /* 0 ALU, 1 load / store, 2 multiply */
} sched_node_t;

/// The scheduler's workspace (blk_t.sched): plain data, nothing in it survives a call.
typedef struct {
    sched_node_t node[SCHED_MAX];
    uint32_t word[SCHED_MAX], info[SCHED_MAX];
    uint32_t vids[SCHED_MAX];  /* per word, a byte per register field: the value it reads or writes (0xFF none) */
    uint32_t prio[SCHED_MAX];  /* the longest latency-weighted path to the end */
    uint32_t ready[SCHED_MAX]; /* the first cycle a word may issue in */
    uint32_t out[SCHED_MAX];
    uint8_t npred[SCHED_MAX], issued[SCHED_MAX], order[SCHED_MAX];
    uint8_t vorig[SCHED_MAX], vfirst[SCHED_MAX], vlast[SCHED_MAX],
        vassign[SCHED_MAX];            /* per value: its original register, first and last position, its register */
    uint8_t cur[4], newv[4];           /* the value in r0-r3 now, and the ones the word being decoded defines */
    uint8_t dep[SCHED_MAX][SCHED_MAX]; /* dep[i][j], j < i: 0 none, else the edge's latency + 1 */
} sched_ws_t;

/// Reorder the words in [start, end) and rename their r0-r3: returns 1 if they were rewritten, 0 if left alone (too short or too long, an encoding it does
/// not know, more than four values live at once). d0 is the offset of the cpu state's D0 from r5, which tells a D register slot from other cpu state.
uint32_t blk_sched(uint32_t *start, uint32_t *end, sched_ws_t *ws, uint32_t d0);

#endif
