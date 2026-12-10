@ pjit/blk.s -- the block runtime's assembly (docs/design/BLOCK_RUNTIME.md): hot code, promoted from the slot cache (runtime_dr.s, docs/design/TIERING.md).
@
@ The router (pjit_goto), the exit trampolines and guards, the interrupt latch's unlinking, and the instruction templates the translator (pjit/blktrans.c) copies
@ into blocks.
@
@ Worlds. Guest code and the exit stubs run E=BE with the flags live. The router and translator run in a private world: the guest's A0-A7 (r6-r13) are parked in
@ pjit_blk.park, sp is a private stack, E=LE, the flags are parked in cpu->jmp_cpsr (GE, which holds X, is never written here, so it survives). r5 (the
@ dispatch table, cpu_t just below it) is never touched. The translator and the bcache routines are C (AAPCS: they keep r4-r11).
@
@ Exit stubs (3 words each, after the code):  mov lr,pc ; b pjit_blk_exit[_one] ; .word <guest target>
@ The first time a stub is taken the router links it (bc_link: the `mov lr,pc` becomes `b <target block>`; the cache unlinks it when the target dies).

        .include "ipl.inc"
        .syntax unified
        .arm
        .text
        .include "asm_offsets.inc"
        .include "byteorder.inc"

        .ifndef PJIT_BLK_PROF
        .set    PJIT_BLK_PROF, 0                @ (Makefile BLK_PROF=1: the router's share of the translator's profile, pjit_blk.prof[8])
        .endif
        .equ    VEC_ADDRESSERR, 3
        .equ    S_FLAG,  CPU_SPILL + 28         @ "r4 already holds the guest PC" (exceptions), as in runtime_dr.s

        .macro  UNMASK t1, t2                   @ clear the I bit if cpu->irq_unmask says so; no flag touched
        ldrb    \t1, [r5, #CPU_IRQ_UNMASK_LO]
        mrs     \t2, cpsr
        bic     \t2, \t2, \t1
        msr     cpsr_c, \t2
        .endm

        .macro  PMARK idx                       @ BLK_PROF=1: add the cycles since the previous mark to phase \idx (r8 = the runtime; no flag touched)
        .if     PJIT_BLK_PROF
        push    {r0, r1, r2}
        mrc     p15, 0, r0, c9, c13, 0
        ldr     r1, [r8, #BLK_PROF_LAST]
        sub     r2, r0, r1
        str     r0, [r8, #BLK_PROF_LAST]
        ldr     r1, [r8, #(BLK_PROF + 4 * \idx)]
        add     r1, r1, r2
        str     r1, [r8, #(BLK_PROF + 4 * \idx)]
        pop     {r0, r1, r2}
        .endif
        .endm

        .macro  GET reg, sym                    @ \reg = the address of \sym (E-independent)
        movw    \reg, #:lower16:\sym
        movt    \reg, #:upper16:\sym
        .endm

@ =================================================================================================================================
@ The router.  pjit_goto: r0 = the guest address to continue at; E=BE, the guest's flags live (nothing here may rely on r0-r3 being preserved).
@ Every control transfer that is not a linked block-to-block branch comes through here, as does pjit_run.
        .global pjit_blk_slow
pjit_blk_slow:
        mov     r1, #0                          @ no stub to link
        .global pjit_blk_go
pjit_blk_go:                            @ r0 = target, r1 = the stub that led here (0 none, 1 interpret-one)
        mrs     r2, cpsr
        SETEND_LE
        str     r2, [r5, #CPU_JMP_CPSR]
        b       pjit_blk_park

        .global pjit_blk_park
pjit_blk_park:
        cpsid   i                              @ the router and translator run with the host IRQ masked (the latch would patch links under it); the ways back into guest code unmask
        GET     r3, pjit_blk
        str     r1, [r3, #BLK_STUB_IN]
        str     r0, [r3, #BLK_TARGET]
        mov     r2, #0
        str     r2, [r3, #BLK_GVEC]
        add     r2, r3, #BLK_PARK
        stmia   r2, {r6-r13}                    @ A0-A7
        ldr     sp, [r3, #BLK_STACK]
        mov     r8, r3                          @ r8 = the block runtime's state, kept across the bc calls
        .if     PJIT_BLK_PROF
        mrc     p15, 0, r2, c9, c13, 0
        str     r2, [r8, #BLK_PROF_LAST]
        .endif
        mov     r9, r0                          @ r9 = the target
        ldr     r10, [r8, #BLK_STUB_IN]
        mov     r0, r10                         @ the epoch of the stub's segment now: if translating the target reclaims that segment the stub is gone and must not be linked (bc_link would patch whatever is there)
        bl      blk_stub_epoch
        str     r0, [r8, #BLK_STUB_EP]
        mov     r0, r9                          @ (the target again)
        cmp     r10, #20                        @ BLK_STUB_CODE: the slot router found an unregistered line of guest code (pjit_platform_code)
        beq     pjit_blk_code
        ldr     r1, [r5, #CPU_FLUSH_REQ]        @ a guest write hit translated code: flush both tiers now, with the guest parked and on this private stack
        cmp     r1, #0
        bne     pjit_blk_flush
pjit_blk_cont:
        ldr     r1, [r8, #BLK_N_ROUTE]
        add     r1, r1, #1
        str     r1, [r8, #BLK_N_ROUTE]
        ldrb    r1, [r5, #CPU_IRQ_LEVEL_LO]     @ the poll: a posted level that beats the SR mask is delivered now, at this boundary (the flag only brought us here)
        IRQ_VERIFY r1, r2, r3
        mov     r2, #0
        str     r2, [r5, #CPU_IRQ_FLAG]
        ldr     r2, [r5, #CPU_TAGS_BE]          @ the slot router's fast path is back
        str     r2, [r5, #CPU_TAGS_GOTO]
        mov     r2, #0
        cmp     r1, #0
        beq     1f
        cmp     r1, #7
        beq     pjit_blk_irq
        ldrb    r2, [r5, #CPU_SR]
        and     r2, r2, #7
        cmp     r1, r2
        bhi     pjit_blk_irq
1:
.Lblk_target:
        tst     r0, #1
        bne     pjit_blk_odd
        cmp     r10, #1
        beq     pjit_blk_one                    @ interpret one instruction (the block ended in front of it)
        ldr     r2, [r5, #CPU_XLAT]             @ the translate map: a megabyte whose entry is 0 is interpreted
        lsr     r1, r0, #20
        add     r2, r2, r1, lsl #1
        ldrh    r2, [r2]
        cmp     r2, #0
        beq     pjit_blk_interp
        ldrh    r1, [r0]                        @ a jump-table vector (JMP abs.L) is followed, never translated (pjit_goto_miss says why), and the stub that led here is not linked:
        MOVW_G16 r2, 0x4EF9                 @ a SetFunction would not reach a stub linked to the old target. (0x4EF9 read little-endian)
        cmp     r1, r2
        bne     2f
        ldrh    r1, [r0, #2]
        ldrh    r2, [r0, #4]
        REV16_LE        r1, r1
        REV16_LE        r2, r2
        orr     r1, r2, r1, lsl #16             @ the vector's target
        cmp     r1, r0
        beq     2f                              @ (a vector to itself is translated: the guest loops there, and its exit stub polls for interrupts)
        ldr     r2, [r8, #BLK_GVEC]
        and     r3, r10, #3
        cmp     r2, #0
        cmpeq   r3, #3                          @ a guarded stub, and the first vector on the way: it is linked to the vector's target behind a guard that reads the
        movne   r10, #0                         @ vector on every call (pjit_blk_gvec), so a SetFunction is seen
        strne   r10, [r8, #BLK_STUB_IN]
        str     r0, [r8, #BLK_GVEC]
        mov     r0, r1
        mov     r9, r1
        str     r1, [r8, #BLK_TARGET]
        b       .Lblk_target
2:
        mov     r1, r0
        mov     r0, r8
        bl      bc_lookup
        cmp     r0, #0
        bne     1f
        cmp     r10, #12                        @ BLK_STUB_PROMOTE (8; 12: a target that had a block before): the slot router found this target hot: translate it
        cmpne   r10, #8
        beq     pjit_blk_force
        mov     r0, r9                          @ a block exit to a target that has no block: that is one more event for the counter; below the threshold the slot tier runs it
        bl      pjit_tier_count
        cmp     r0, #0
        .ifndef PJIT_TIER_NOSLOT
        beq     pjit_blk_to_slot
        .endif
pjit_blk_force:
        ldr     r0, [r8, #BLK_TIER_PAUSE]       @ the thrash guard: while it is refusing promotions the target stays in the slot tier
        cmp     r0, #0
        subne   r0, r0, #1
        strne   r0, [r8, #BLK_TIER_PAUSE]
        bne     pjit_blk_to_slot
        mov     r0, r9
        bl      blk_translate
        ldr     r1, [r8, #BLK_STUB_IN]          @ a build: counted; a rebuild (the target had a block before) too. Per epoch of 32 builds, more than 8 rebuilds = the arena is too small for the
        ldr     r2, [r8, #BLK_TIER_BUILDS]      @ hot code (blocks evicted and rebuilt): refuse the next 256 promotions, so a thrashing arena costs no more than the slot tier
        ldr     r3, [r8, #BLK_TIER_REBUILDS]
        add     r2, r2, #1
        cmp     r1, #12
        addeq   r3, r3, #1
        cmp     r2, #32
        blo     2f
        cmp     r3, #8
        movhi   r1, #256
        strhi   r1, [r8, #BLK_TIER_PAUSE]
        mov     r2, #0
        mov     r3, #0
2:      str     r2, [r8, #BLK_TIER_BUILDS]
        str     r3, [r8, #BLK_TIER_REBUILDS]
1:      mov     r11, r0                         @ r11 = the block
        ldr     r10, [r8, #BLK_STUB_IN]         @ (the translator uses r10)
        cmp     r10, #0x100
        blo     4f                              @ (a marker, not a stub address)
        mov     r0, r10
        bl      blk_stub_epoch
        ldr     r1, [r8, #BLK_STUB_EP]
        cmp     r0, r1
        movne   r10, #0                         @ the stub's segment was reclaimed during the translation: nothing to link
4:
        cmp     r10, #12
        cmpne   r10, #8
        moveq   r10, #0                         @ (a promotion has no stub to link)
        ldr     r0, [r8, #BLK_TARGET]
        GET     r1, blk_fast                    @ the fast table now has this target
        ubfx    r2, r0, #1, #BLK_FAST_BITS
        add     r1, r1, r2, lsl #3
        REV_LE  r0, r0
        str     r0, [r1]
        REV_LE  r3, r11
        str     r3, [r1, #4]
        cmp     r10, #0
        beq     2f
        and     r3, r10, #3
        cmp     r3, #1
        bne     3f
        ldr     r3, [r8, #BLK_BK_N]             @ a backward jump stub: it is registered while linked (pjit_bk_unlink undoes it when an interrupt is latched). A full registry is emptied
        cmp     r3, #BLK_MAXBK                  @ (every registered link undone; each of those loops links again on its next exit to the router), so a new loop is never left unlinked:
        blo     3f                              @ an unlinked back edge enters the router on every iteration
        bl      pjit_bk_unlink                  @ (clobbers r0-r3, r12; r8-r11 stay)
3:      and     r3, r10, #3
        cmp     r3, #3
        beq     blk_link_guarded
        mov     r0, r8                          @ link the stub that brought us here to its target
        bic     r1, r10, #3
        mov     r2, #0
        tst     r10, #2
        movne   r2, #1                          @ a call stub
        moveq   r12, #12                        @ ... whose patched word is the third, the site word after it; a jump stub's is the fourth word
        movne   r12, #4
        ldr     r12, [r1, r12]
        cmp     r12, #0
        orrne   r2, r2, #4                      @ the stub has a site: bc_link aims it at the target as well
        add     r3, r11, #4                     @ past the load of D0: block code already has it in r4 (blk_d0pass)
        bl      bc_link
.Lblk_linked:
        and     r3, r10, #3
        cmp     r3, #1
        bne     3f
        cmp     r0, #1
        bne     3f
        ldr     r3, [r8, #BLK_BK_N]
        bic     r1, r10, #3
        movw    r2, #BLK_BK
        add     r2, r8, r2
        str     r1, [r2, r3, lsl #2]
        add     r3, r3, #1
        str     r3, [r8, #BLK_BK_N]
3:      ldr     r1, [r8, #BLK_N_EXITS]
        add     r1, r1, r0                      @ (counts the links made, not the attempts)
        str     r1, [r8, #BLK_N_EXITS]
2:      PMARK   8
        mov     r4, r11                         @ (r8-r11 are guest registers again after the ldmia: keep the block in r4, which is not one)
        add     r2, r8, #BLK_PARK
        ldmia   r2, {r6-r13}                    @ the guest's registers
        ldr     r1, [r5, #CPU_JMP_CPSR]
        UNMASK  r2, r3
        SETEND_BE
        msr     cpsr_f, r1
        bx      r4

pjit_blk_interp:                        @ below the threshold: the interpreter, PC = the target
        mov     r4, r9
        add     r2, r8, #BLK_PARK
        ldmia   r2, {r6-r13}
        ldr     lr, [r5, #CPU_PREFETCH_HOOK]
        ldr     r1, [r5, #CPU_JMP_CPSR]
        UNMASK  r2, r3
        SETEND_BE
        str     r4, [r5, #CPU_IPC]
        msr     cpsr_f, r1
        b       pjit_prefetch

pjit_blk_flush:
        bl      pjit_cache_flush                @ (clears cpu->flush_req; r8-r10 survive the call; the stub that led here lies in the ring that was just emptied: it is not linked)
        mov     r0, r9
        cmp     r10, #16                        @ BLK_STUB_FLUSH: the slot router asked: back to it
        mov     r10, #0
        str     r10, [r8, #BLK_STUB_IN]
        beq     pjit_blk_to_slot
        b       pjit_blk_cont

pjit_blk_code:                          @ r9 = a guest address in an unregistered 128-byte line: announce the line (and the 16 bytes an instruction may spill) to the platform
        bic     r0, r9, #127
        mov     r1, #144
        bl      pjit_platform_line
        cmp     r0, #0                          @ 0: the platform keeps the line untranslated (an open page): the interpreter runs it
        beq     pjit_blk_interp
        b       pjit_blk_to_slot

pjit_blk_to_slot:                       @ (E=LE, flags parked, r8 = pjit_blk, r9 = the target) give the guest back to the slot tier
        mov     r0, r9                          @ (r8-r11 are guest registers again after the ldmia)
        add     r2, r8, #BLK_PARK
        ldmia   r2, {r6-r13}
        b       pjit_goto_parked

pjit_blk_one:                           @ the interpreter, for exactly one instruction; it returns through pjit_blk_after_one
        ldr     r1, [r8, #BLK_N_ONE]
        add     r1, r1, #1
        str     r1, [r8, #BLK_N_ONE]
        mov     r4, r9
        add     r2, r8, #BLK_PARK
        ldmia   r2, {r6-r13}
        GET     lr, pjit_blk_after_one
        ldr     r1, [r5, #CPU_JMP_CPSR]
        UNMASK  r2, r3
        SETEND_BE
        str     r4, [r5, #CPU_IPC]
        msr     cpsr_f, r1
        b       pjit_prefetch

pjit_blk_after_one:                     @ E=BE, flags live, cpu->ipc = the next guest PC (the interpreted instruction ended in `bx lr`)
        ldr     r0, [r5, #CPU_IPC]
        b       pjit_goto

pjit_blk_odd:                           @ an odd PC: address error on the fetch
        REV_LE  r4, r9
        str     r4, [r5, #CPU_IPC]
        mov     r0, r9
        add     r2, r8, #BLK_PARK
        ldmia   r2, {r6-r13}
        mov     r1, #1
        str     r1, [r5, #S_FLAG]               @ cpu->ipc already holds the PC
        ldr     r2, [r5, #CPU_JMP_CPSR]
        mov     r1, #0x18                       @ program space, read
        SETEND_BE
        msr     cpsr_f, r2
        svc     #VEC_ADDRESSERR

@ ---- the exit stubs land here: E=BE, flags live, lr = the address of the stub's literal ----
@ (each stores D0 back first: "D0 in r4 inside a block" below)
        .equ    BLK_GOTO, pjit_blk_goto
        .global pjit_blk_goto
pjit_blk_goto:                          @ a block's jump to the router (dynamic JMP / JSR, an RTS that missed its shadow entry): lr stays
        str     r4, [r5, #CPU_D0]
        b       pjit_goto
        .global pjit_blk_exit
pjit_blk_exit:
        str     r4, [r5, #CPU_D0]
        ldr     r0, [lr]
        REV_LE  r0, r0                          @ (the literal was written little-endian)
        sub     r1, lr, #8                      @ the stub: link it
        b       pjit_blk_go
        .global pjit_blk_exit_one
pjit_blk_exit_one:
        str     r4, [r5, #CPU_D0]
        ldr     r0, [lr]
        REV_LE  r0, r0
        mov     r1, #1
        b       pjit_blk_go
        .global pjit_blk_call_exit
pjit_blk_call_exit:                     @ a call stub's `bl`: lr = the stub's end, the patchable word is lr - 4; r0 = the target
        str     r4, [r5, #CPU_D0]
        sub     r1, lr, #4
        orr     r1, r1, #2                      @ (a call stub)
        b       pjit_blk_go

        .global pjit_blk_exit_b
pjit_blk_exit_b:                        @ a backward jump stub (its link is undone whenever an interrupt is latched, so the router polls): lr = the literal, the patched word is lr - 8
        str     r4, [r5, #CPU_D0]
        ldr     r0, [lr]
        REV_LE  r0, r0
        sub     r1, lr, #8
        orr     r1, r1, #1
        b       pjit_blk_go

@ A guarded stub (a dynamic JSR / JMP: the target is computed, so it can differ from one execution to the next) is three words:
@     nop                          linked: bl pjit_blk_gptr, or bl pjit_blk_gvec when the target was a JMP abs.L vector
@     bl pjit_blk_gcall_exit       linked: b <the target's block>  (a type-3 link: when the block dies, bc_turnover puts the bl back)
@     .word <guest target>         big-endian: the target, or the vector's target
@ The guard compares, with the guest's flags saved and put back (JSR and JMP leave the CCR alone), and returns to the branch when the target is the one linked;
@ otherwise it goes to the router, which does not relink the stub (a call site with several targets does not thrash). E=BE, flags live; r0 = the target; r1-r3 free.
        .global pjit_blk_gcall_exit
pjit_blk_gcall_exit:                    @ the stub's second word, unlinked: lr = its third word. Linked only once the target (a vector's target) has a block; until then the
        str     r4, [r5, #CPU_D0]               @ router's fast path, as for any dynamic transfer (a target that never gets one, in chip RAM, pays nothing more)
        mrs     r1, cpsr
        mov     r2, r0                          @ the key in blk_fast: the target, or the target of the vector there
        tst     r0, #1
        bne     9f
        ldrh    r3, [r0]
        sub     r3, r3, #0x4E00
        teq     r3, #0xF9
        ldreqh  r2, [r0, #2]
        ldreqh  r3, [r0, #4]
        orreq   r2, r3, r2, lsl #16
        movw    r3, #:lower16:blk_fast
        movt    r3, #:upper16:blk_fast
        ubfx    r4, r2, #1, #BLK_FAST_BITS      @ (r4 is free: D0 is stored)
        add     r3, r3, r4, lsl #3
        ldr     r4, [r3]                        @ (E=BE: the entry's guest address)
        teq     r4, r2
        bne     9f
        msr     cpsr_f, r1
        sub     r1, lr, #8
        orr     r1, r1, #3                      @ (a guarded stub)
        b       pjit_blk_go
9:      msr     cpsr_f, r1
        b       pjit_goto
        .global pjit_blk_gptr
pjit_blk_gptr:                          @ the target itself must be the one linked: lr = the stub's second word
        mrs     r1, cpsr
        ldr     r2, [lr, #4]
        teq     r2, r0
        bne     1f
        msr     cpsr_f, r1
        bx      lr
1:      msr     cpsr_f, r1
        b       BLK_GOTO
        .global pjit_blk_gvec
pjit_blk_gvec:                          @ the target must still be JMP abs.L to the address linked (a SetFunction rewrites the vector, not the call site)
        mrs     r1, cpsr
        tst     r0, #1
        bne     1b                              @ (an odd target: the router raises the address error)
        ldrh    r2, [r0]
        sub     r2, r2, #0x4E00
        teq     r2, #0xF9
        ldreqh  r2, [r0, #2]
        ldreqh  r3, [r0, #4]
        orreq   r2, r3, r2, lsl #16
        ldreq   r3, [lr, #4]
        teqeq   r2, r3
        bne     1b
        msr     cpsr_f, r1
        bx      lr
        .global pjit_blk_gvec_end
pjit_blk_gvec_end:                      @ (a fault reading the vector is a fault in block code: the abort handler takes D0 from r4)

@ linking a guarded stub (E=LE, flags parked, r8 = pjit_blk, r10 = the stub | 3, r11 = the target's block): its first word becomes the guard's `bl`, its third the target, and bc_link
@ aims its second at the block
blk_link_guarded:
        bic     r1, r10, #3
        ldr     r2, [r8, #BLK_GVEC]
        GET     r0, pjit_blk_gptr
        GET     r3, pjit_blk_gvec
        cmp     r2, #0
        movne   r0, r3
        sub     r0, r0, r1
        sub     r0, r0, #8
        mov     r0, r0, asr #2
        bic     r0, r0, #0xFF000000
        orr     r0, r0, #0xEB000000
        REV_BE  r0, r0                          @ (an instruction: little-endian in memory)
        str     r0, [r1]
        ldr     r0, [r8, #BLK_TARGET]
        REV_LE  r0, r0
        str     r0, [r1, #8]
        mcr     p15, 0, r1, c7, c11, 1          @ DCCMVAU, ICIMVAU: the first word (bc_link makes the second visible and empties the branch predictor)
        mcr     p15, 0, r1, c7, c5, 1
        dsb
        mov     r0, r8
        add     r1, r1, #4
        mov     r2, #3
        add     r3, r11, #4                     @ past the load of D0
        bl      bc_link
        b       .Lblk_linked

@ the router found a deliverable level: r8 = the runtime, r9 = the guest PC to resume. E=LE, flags parked, A0-A7 parked.
pjit_blk_irq:
        mov     r4, r9
        REV_LE  r1, r9
        str     r1, [r5, #CPU_IPC]
        add     r2, r8, #BLK_PARK
        ldmia   r2, {r6-r13}
        b       pjit_irq_deliver

@ RTS: r0 = the popped return address, sp = A7 after the pop (the key the call used: A7 before its push). The shadow entry holds the guest return address and the host
@ continuation; a match returns with `bx lr`, which the hardware return predictor follows. E=BE, flags live (nothing here sets any).
        .global pjit_blk_rts
pjit_blk_rts:
        and     r2, sp, #0x3FC
        add     r3, r5, r2, lsl #1
        ldr     r1, [r3, #CPU_SHADOW]
        ldr     lr, [r3, #(CPU_SHADOW + 4)]
        eor     r1, r1, r0
        clz     r1, r1
        lsr     r1, r1, #5
        add     pc, pc, r1, lsl #2
        nop
        b       BLK_GOTO
        bx      lr

@ Empties blk_fast: every entry becomes {guest key = an odd address (a big-endian 1), block = the slow path}. A zeroed entry would be {0, 0}, and a transfer to GUEST address 0 (a NULL
@ function pointer, an unset vector) matches it and branches to HOST address 0: the key is odd so that no even target matches, and the block word is the router's slow path (stored
@ byte-swapped like every block pointer: the fast path reads it big-endian) so that an odd target (an address error to come) that does match lands in the router, not at 0.
@ Any mode, E=LE data; callable from C; clobbers r0-r3.
        .global pjit_blk_fast_clear
        .type   pjit_blk_fast_clear, %function
pjit_blk_fast_clear:
        GET     r0, blk_fast
        add     r1, r0, #(8 << BLK_FAST_BITS)
        MOV_BE32 r2, 1                       @ the key: an odd address, as a big-endian 1
        GET     r3, pjit_goto_slow
        REV_LE  r3, r3
1:      str     r2, [r0], #4
        str     r3, [r0], #4
        cmp     r0, r1
        blo     1b
        bx      lr

@ the cache calls this (E=LE, r0 = the bcache) whenever a segment is entered or everything is flushed: the fast table and the shadow stack name blocks that may be gone.
@ Clobbers r0-r3 only.
        .global blk_hook
blk_hook:
        push    {lr}
        bl      pjit_bk_unlink                  @ (the stubs it names may be in the segment about to be overwritten)
        bl      pjit_blk_fast_clear
        pop     {lr}
        movw    r0, #:lower16:(pjit_arena + CPU_SIZE + CPU_SHADOW)
        movt    r0, #:upper16:(pjit_arena + CPU_SIZE + CPU_SHADOW)
        add     r1, r0, #2048
        mov     r2, #0x01000000                 @ the guest address field of an empty entry: odd, as a big-endian 1
        mov     r3, #0
2:      str     r2, [r0], #4
        str     r3, [r0], #4
        cmp     r0, r1
        blo     2b
        bx      lr

@ Undo every registered backward link: the stub's first word goes back to `mov lr,pc` and the first branch site back to the stub, exactly as bc's turnover restores a
@ stub (its link record stays: bc_link does not file a second one). Called by the IRQ latch (so a loop that never leaves chained blocks reaches the router within one
@ iteration and the router polls) and by blk_hook. Any mode, any endianness of data; clobbers r0-r3, r12.
        .global pjit_bk_unlink
pjit_bk_unlink:
        GET     r0, pjit_blk
        ldr     r1, [r0, #BLK_BK_N]
        cmp     r1, #0
        bxeq    lr
        mov     r2, #0
        str     r2, [r0, #BLK_BK_N]
        movw    r2, #BLK_BK
        add     r2, r0, r2
        push    {r4}
1:      ldr     r3, [r2], #4
        .ifdef  PJIT_BK_DEBUG
        push    {r0-r3, r12, lr}                @ (debug) is this still a stub?
        mov     r0, r3
        bl      blk_bk_check
        pop     {r0-r3, r12, lr}
        .endif
        movw    r12, #0xE00F
        movt    r12, #0xE1A0                    @ mov lr, pc
        REV_BE  r12, r12                        @ (an instruction: little-endian in memory)
        str     r12, [r3]
        mcr     p15, 0, r3, c7, c11, 1          @ DCCMVAU
        mcr     p15, 0, r3, c7, c5, 1           @ ICIMVAU
        ldr     r12, [r3, #12]                  @ the site
        cmp     r12, #0
        beq     2f
        sub     r4, r3, r12
        sub     r4, r4, #8
        mov     r4, r4, asr #2
        bic     r4, r4, #0xFF000000
        ldr     r0, [r12]
        REV_BE  r0, r0
        and     r0, r0, #0xFF000000
        orr     r4, r4, r0
        REV_BE  r4, r4
        str     r4, [r12]
        mcr     p15, 0, r12, c7, c11, 1
        mcr     p15, 0, r12, c7, c5, 1
2:      subs    r1, r1, #1
        bne     1b
        mov     r0, #0
        mcr     p15, 0, r0, c7, c5, 6           @ BPIALL
        dsb
        isb
        pop     {r4}
        bx      lr

@ =================================================================================================================================
@ The instruction templates the translator copies into blocks (pjit/blktrans.c), assembled here so their encodings come from the assembler.

@ the index-register loads of the d8(An,Xn) / d8(PC,Xn) prefixes: ((A * 2 + long) * 2 + (rd - 1)) * 8 + xr
        .macro  AROW op, rd
        \op     r\rd, r6
        \op     r\rd, r7
        \op     r\rd, r8
        \op     r\rd, r9
        \op     r\rd, r10
        \op     r\rd, r11
        \op     r\rd, r12
        \op     r\rd, r13
        .endm
        .global blk_xtab, blk_rtstpl, blk_ctpl_a, blk_ctpl_b, blk_dtpl_a, blk_dtpl_b, blk_dbtpl
blk_xtab:
        .irp    rd, 1, 2
        .irp    xr, 0, 1, 2, 3, 4, 5, 6, 7
        .if     \xr == 0
        sxth    r\rd, r4                        @ D0
        .else
        ldrsh   r\rd, [r5, #(CPU_D0 + 4 * \xr + 2)]
        .endif
        .endr
        .endr
        .irp    rd, 1, 2
        .irp    xr, 0, 1, 2, 3, 4, 5, 6, 7
        .if     \xr == 0
        mov     r\rd, r4
        .else
        ldr     r\rd, [r5, #(CPU_D0 + 4 * \xr)]
        .endif
        .endr
        .endr
        AROW    sxth, 1
        AROW    sxth, 2
        AROW    mov, 1
        AROW    mov, 2

@ DBcc's counter: DBcc Dn without touching the flags -- ldrsh / sub / strh the low word, then `clz` tells whether it reached -1 and `add pc` skips the branch
        .macro  DBTPL n
        .if     \n == 0
        sxth    r0, r4                          @ D0
        sub     r0, r0, #1
        bfi     r4, r0, #0, #16
        .else
        ldrsh   r0, [r5, #(CPU_D0 + 4 * \n + 2)]
        sub     r0, r0, #1
        strh    r0, [r5, #(CPU_D0 + 4 * \n + 2)]
        .endif
        add     r3, r0, #1
        clz     r3, r3
        lsr     r3, r3, #5
        add     pc, pc, r3, lsl #2
        nop
        .endm
@ the call sequences (copied into blocks): the shadow key is A7 before the push; the host continuation is the word after the `bl`
blk_rtstpl:
        and     r2, sp, #0x3FC
        add     r3, r5, r2, lsl #1
        ldr     r1, [r3, #CPU_SHADOW]
        ldr     lr, [r3, #(CPU_SHADOW + 4)]
        eor     r1, r1, r0
        clz     r1, r1
        lsr     r1, r1, #5
        add     pc, pc, r1, lsl #2
        nop
blk_ctpl_a:
        and     r2, sp, #0x3FC
blk_ctpl_b:
        str     r0, [sp, #-4]!
        add     r3, r5, r2, lsl #1
        str     r0, [r3, #CPU_SHADOW]
        add     r1, pc, #4
        str     r1, [r3, #(CPU_SHADOW + 4)]
blk_dtpl_a:
        and     r2, sp, #0x3FC
blk_dtpl_b:                             @ (the dynamic call: the return address is in r3, the target in r0)
        str     r3, [sp, #-4]!
        add     r2, r5, r2, lsl #1
        str     r3, [r2, #CPU_SHADOW]
        add     r1, pc, #4
        str     r1, [r2, #(CPU_SHADOW + 4)]
blk_dbtpl:
        .irp    n, 0, 1, 2, 3, 4, 5, 6, 7
        DBTPL   \n
        .endr
