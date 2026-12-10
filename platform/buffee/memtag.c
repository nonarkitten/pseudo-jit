/*
 * memtag.c -- the resident tag that adds the board's RAM regions to exec's memory list.
 *
 * Kickstart 3.1's coldstart scan (F80E42) walks $F80000-$FFFFFF and $F00000-$F7FFFF for RomTags (checked once with a ROM scanner against the 40.63 image). The
 * lower half of the MapROM megabyte is ours, so a RomTag there is found without touching the Kickstart image. Its init (COLDSTART, priority 106: after
 * expansion.library has configured the real boards, before 'diag init') is 68K code that calls exec AddMemList for each accepted region from the table that
 * follows it. Regions at the A500's slow RAM ($C00000-$DFFFFF) are left to exec's own probe. Exec may already know part of a region: a RAM board on the bus
 * that autoconfigured at the same addresses (a Kipper2k's 8 MB at $200000, a MiniMig core's 2 MB) is then the board's DRAM in the guest's eyes, and exec keeps
 * the entry it made for it while expansion.library ran (ExecBase moves there, as onto any early fast RAM). The tag adds the rest, a megabyte at a time: a
 * megabyte where exec knows any 64 KB block (the smallest Zorro II board; TypeOfMem of the block's address + 32, since a MemHeader at a board's base is not in
 * its own range) is left to exec, and each run of the others becomes one AddMemList.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "memtag.h"

uint32_t buffee_memtag(uint8_t *t, uint32_t G, const memtag_region_t *rg, unsigned n) {
    uint8_t *q = t;
#define B(v) (*q++ = (uint8_t)(v))
#define W(v) (B((v) >> 8), B(v))
#define L(v) (W((v) >> 16), W(v))
    static const char nm[] = "buffee.ram", id[] = "buffee.ram 1.0 (Buffee memory regions)";
    uint32_t nm_o = 26, id_o = nm_o + sizeof nm, code_o = (id_o + sizeof id + 1) & ~1u, tab_o = code_o + 120, end_o = tab_o + 12 * (MEMTAG_MAX + 1);
    W(0x4AFC);
    L(G);
    L(G + end_o);
    B(0x01);
    B(1);
    B(0);
    B(106);
    L(G + nm_o);
    L(G + id_o);
    L(G + code_o);
    for (unsigned i = 0; i < sizeof nm; i++) B(nm[i]);
    for (unsigned i = 0; i < sizeof id; i++) B(id[i]);
    while ((unsigned)(q - t) < code_o) B(0);
    W(0x48E7);
    W(0x3F20); //         movem.l d2-d7/a2,-(a7)
    W(0x45FA);
    W(tab_o - (code_o + 6)); //         lea tab(pc),a2
    W(0x282A);
    W(4);      // region: move.l 4(a2),d4     (size; 0 ends the table)
    W(0x674E); //         beq.s done
    W(0x2612); //         move.l (a2),d3       (d3: the megabyte looked at)
    W(0xD883); //         add.l d3,d4          (d4: the region's end)
    W(0x7A00); //         moveq #0,d5          (d5: where a run of megabytes to add starts; 0 none)
    W(0xB684); // mb:     cmp.l d4,d3
    W(0x6436); //         bcc.s last
    W(0x2C03); //         move.l d3,d6         (d6: its 64 KB block)
    W(0x2E03); //         move.l d3,d7
    W(0x0687);
    L(0x100000); //         add.l #$100000,d7    (d7: its end)
    W(0x2246);   // block:  movea.l d6,a1
    W(0x43E9);
    W(32); //         lea 32(a1),a1
    W(0x4EAE);
    W(0xFDEA); //         jsr -534(a6)         TypeOfMem
    W(0x4A80); //         tst.l d0
    W(0x6612); //         bne.s known
    W(0x0686);
    L(0x10000); //         add.l #$10000,d6
    W(0xBC87);  //         cmp.l d7,d6
    W(0x65E8);  //         bcs.s block
    W(0x4A85);  //         tst.l d5             (a megabyte exec does not know: a run starts or goes on)
    W(0x660C);  //         bne.s next
    W(0x2A03);  //         move.l d3,d5
    W(0x6008);  //         bra.s next
    W(0x4A85);  // known:  tst.l d5             (a run ends before it)
    W(0x6704);  //         beq.s next
    W(0x611C);  //         bsr.s add
    W(0x7A00);  //         moveq #0,d5
    W(0x2607);  // next:   move.l d7,d3
    W(0x60C6);  //         bra.s mb
    W(0x4A85);  // last:   tst.l d5             (a run that reaches the region's end)
    W(0x6704);  //         beq.s nreg
    W(0x2604);  //         move.l d4,d3
    W(0x610E);  //         bsr.s add
    W(0x45EA);
    W(12);     // nreg:   lea 12(a2),a2
    W(0x60AC); //         bra.s region
    W(0x4CDF);
    W(0x04FC); // done:   movem.l (a7)+,d2-d7/a2
    W(0x7000);
    W(0x4E75); //         moveq #0,d0 ; rts
    W(0x2003); // add:    move.l d3,d0         (the run d5..d3)
    W(0x9085); //         sub.l d5,d0          (size)
    W(0x222A);
    W(8);      //         move.l 8(a2),d1      (attributes)
    W(0x7400); //         moveq #0,d2          (priority)
    W(0x2045); //         movea.l d5,a0        (base)
    W(0x43FA);
    W(nm_o - (code_o + 114)); //         lea name(pc),a1
    W(0x4EEE);
    W(0xFD96); //         jmp -618(a6)         AddMemList, which returns to add's caller
    for (unsigned i = 0; i < n && i < MEMTAG_MAX; i++) {
        L(rg[i].base);
        L(rg[i].size);
        L(0x5); // MEMF_PUBLIC | MEMF_FAST (no MEMF_24BITDMA: no DMA master can reach this RAM)
    }
    L(0);
    L(0);
    L(0);
#undef L
#undef W
#undef B
    return (uint32_t)(q - t);
}
