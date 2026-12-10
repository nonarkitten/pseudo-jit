@ pjit/runtime_dr.s -- the slot cache: the router, the entry into the fill (pjit/slotfill.c), and the control-flow cores the cached code branches into.
@
@ Geometry (pjit.h): a cache of 1024 lines (CL) spanning 512 KB of guest code. A CL covers 512 guest bytes, 256 guest halfwords with a slot of DR_SLOT_BYTES
@ host bytes each, so guest address -> host address is arithmetic:
@     host = cache_data + ((guest & (2^19 - 1)) << DR_G2H_)
@ and each CL has a 16-bit tag (guest >> 19), each of its cache-line entries (CLE, 8 slots, 16 guest bytes) one in pjit_cle_tags: a CLE is valid when it
@ carries its line's tag. A valid CLE's untranslated slots are `bl pjit_fill`: the first time execution enters one, the fill translates the guest code from
@ that slot to the end of its CLE. The last slot of every CL is never written (it stays a `bl pjit_fill`), and anything that cannot be translated is
@ single-stepped by the interpreter with LR = pjit_resume, which re-enters the cache at the next instruction.
@
@ The router and the fill's entry run E=LE and bracket that with `setend le` ... `setend be`; the guest's flags are live on entry from cached code and are
@ parked in cpu->jmp_cpsr first and put back just before the jump. The fill itself is C, in the block router's private world (blk.s): the guest's A0-A7
@ parked in pjit_blk.park, a stack of its own.
        .include        "ipl.inc"
        .syntax unified
        .arm
        .text
                .ifdef  PJIT_PAD
        .rept   PJIT_PAD
        nop
        .endr
        .endif
.include "asm_offsets.inc"
.include "byteorder.inc"

        .equ    VEC_ADDRESSERR, 3
        .equ    VEC_INTERP, 0x120                       @ PJIT_VEC_INTERP in pjit.h
        .equ    DR_SPAN_BITS,   DR_TAG_SHIFT            @ 19: log2 of the guest bytes the cache covers
        .equ    S_FLAG,  CPU_SPILL + 28                 @ "r4 already holds the guest PC" (exceptions)
        .ifndef PJIT_TIER_T
        .set    PJIT_TIER_T, 64                 @ tiered build: taken-transfer events at one target before it is promoted to a block (1..64: a backward branch counts in a byte; 0 = never)
        .endif
        .set    PJIT_TIER_TB, 1                  @ the count's trigger bit: the smallest TB with 2^TB >= PJIT_TIER_T (7 for 128); the 'promoted before' mark is the bit above it
        .rept   10
        .if     (1 << PJIT_TIER_TB) < PJIT_TIER_T
        .set    PJIT_TIER_TB, PJIT_TIER_TB + 1
        .endif
        .endr
        .set    PJIT_TIER_K, (1 << PJIT_TIER_TB) + 1 - PJIT_TIER_T    @ a new target's first count; the count has bit TB set after PJIT_TIER_T events
        .set    PJIT_TIER_MARK, 1 << (PJIT_TIER_TB + 1)
        .set    PJIT_TIER_ON, PJIT_TIER_T

@ The same, for code running big-endian with the flags live (the cores): the pointers come from their
@ byte-swapped copies and the tag, stored by little-endian code, is swapped back.
        .macro  HOST2GUEST_BE rd, t1, t2
        ldr     \t1, [r5, #CPU_CACHE_BE]
        sub     \rd, \rd, \t1
        ldr     \t1, [r5, #CPU_TAGS_BE]
        lsr     \t2, \rd, #DR_CLE_HSHIFT_       @ the CLE (pjit_cle_tags: a valid CLE carries its line's tag)
        add     \t1, \t1, \t2, lsl #1
        ldrh    \t1, [\t1]
        REV16_LE        \t1, \t1
        lsr     \rd, \rd, #DR_G2H_
        orr     \rd, \rd, \t1, lsl #DR_TAG_SHIFT
        .endm

@ clear the I bit if cpu->irq_unmask says so (the latch model: guest code runs with the host's IRQ enabled); no guest flag touched
        .macro  UNMASK t1, t2
        ldrb    \t1, [r5, #CPU_IRQ_UNMASK_LO]
        mrs     \t2, cpsr
        bic     \t2, \t2, \t1
        msr     cpsr_c, \t2
        .endm

@ ---- the router --------------------------------------------------------------
@ pjit_goto:  r0 = the guest address to continue at; the guest's flags
@ are live; E=BE. Interpretive in a megabyte the translate map (cpu->xlat) marks 0, otherwise through the cache.
@ The fast path (E=BE, flags live and left alone): the target is a hit if the line's tag is the
@ target's, the address is even and no interrupt is latched; the three are folded into one
@ number (zero = hit) with USAT, and a computed jump picks `bx host` or the slow path. Nothing sets
@ a flag, so nothing is parked.
        .balign 64
        .skip   40                              @ (so that pjit_jsr_ind's 24 bytes end where pjit_goto starts: it falls into it)
        .global pjit_jsr_ind
pjit_jsr_ind:                           @ JSR (An) / d16(An): r0 = the guest return address, r1 = the target, lr = the next instruction (exact)
        str     r0, [sp, #-4]!
        .global pjit_goto_r1
pjit_goto_r1:                           @ pjit_goto with the target in r1 (JMP (d8,PC,Xn) with 2-word slots)
        mov     r0, r1
        .balign 64                       @ (hot core: its address, and so its branch target buffer sets, must not depend on what precedes it)
        .global pjit_goto
        .type   pjit_goto, %function
pjit_goto:
        @ tiered build: a promoted block is found first (the table blk.s keeps: {guest, block}, both byte-swapped), flag-free
        movw    r1, #:lower16:blk_fast
        movt    r1, #:upper16:blk_fast
        ubfx    r2, r0, #1, #BLK_FAST_BITS
        add     r1, r1, r2, lsl #3
        ldr     r2, [r1]
        ldr     r3, [r1, #4]
        eor     r2, r2, r0
        clz     r2, r2
        lsr     r2, r2, #5
        eor     r2, r2, #1                      @ 0 = a promoted block, 1 = none
        add     pc, pc, r2, lsl #2              @ pc reads as .+8: the entry below the nop
        nop
        bx      r3
        ldr     r2, [r5, #CPU_TAGS_GOTO]        @ the CLE tags (pjit_cle_tags), or an all-miss array while an interrupt is latched (the slow path has them)
        ubfx    r1, r0, #4, #(DR_SPAN_BITS - 4) @ the CLE: 16 guest bytes
        add     r2, r2, r1, lsl #1
        ldrh    r2, [r2]
        ubfx    r3, r0, #0, #DR_SPAN_BITS       @ the offset into the cache's span
        REV16_LE        r2, r2                          @ (the tag was stored little-endian)
        eor     r2, r2, r0, lsr #DR_TAG_SHIFT   @ 0 when it is this address's tag
        and     r1, r0, #1
        orr     r2, r2, r1                      @ an odd address is never a hit
        ldr     r1, [r5, #CPU_CACHE_BE]
        usat    r2, #1, r2                      @ 0 = hit, 1 = anything else
        add     r1, r1, r3, lsl #DR_G2H_        @ the host address of the target's first slot word
        .if     PJIT_TIER_ON
        @ tiered build: a slot hit is counted. The table pjit_tier_cnt (1024 x {target, count}, big-endian words, direct-mapped) holds, per index, the last target seen there and
        @ the number of times it was; a different target restarts at K. The count sets bit TB after PJIT_TIER_T events: the target is promoted to a block (pjit_goto_promote).
        @ Flag-free. Hit: the 32 words below run; miss: `add pc` skips them.
        add     pc, pc, r2, lsl #7
        nop
        movw    lr, #:lower16:pjit_tier_cnt
        movt    lr, #:upper16:pjit_tier_cnt
        ubfx    r2, r0, #1, #10
        add     lr, lr, r2, lsl #3
        ldr     r2, [lr]
        ldr     r3, [lr, #4]
        eor     r2, r2, r0
        clz     r2, r2
        lsr     r2, r2, #5                      @ 1 = the entry is this target's
        rsb     r2, r2, #0                      @ -1 = same, 0 = another target's
        sub     r3, r3, #(PJIT_TIER_K - 1)
        and     r3, r3, r2
        add     r3, r3, #PJIT_TIER_K            @ same: count + 1; another: K (the first event of a new target)
        str     r0, [lr]
        str     r3, [lr, #4]
        ubfx    r2, r3, #PJIT_TIER_TB, #1       @ 1 when the count reached the threshold (the bit above is the 'had a block before' mark and rides along)
        add     pc, pc, r2, lsl #2
        nop
        bx      r1                              @ below the threshold: the slot
        b       pjit_goto_promote
        .rept   12
        nop
        .endr
        .else
        add     pc, pc, r2, lsl #2              @ pc reads as .+8: the entry below the nop
        nop
        bx      r1
        .endif
        @ fall into the slow path
        .global pjit_goto_slow
pjit_goto_slow:
        mrs     r1, cpsr
        SETEND_LE
        str     r1, [r5, #CPU_JMP_CPSR]
        .global pjit_goto_parked
pjit_goto_parked:                       @ (E=LE, flags parked) r0 = the target
        .ifdef  PJIT_RTRACE
        @ debug (PJIT_RTRACE): every target the slow path sees goes into the trace ring (pjit_trace) as {target | bit 31, the caller's lr}, big-endian like the
        @ interpreter's entries (PJIT_ITRACE), and freezes with them (pjit_trace_frz): the ring shows how translated code reached an address
        .weak   pjit_trace
        .weak   pjit_trace_pos
        .weak   pjit_trace_frz
        movw    r2, #:lower16:pjit_trace_pos
        movt    r2, #:upper16:pjit_trace_pos
        ldr     r1, [r2]
        REV_LE  r1, r1
        movw    r3, #:lower16:pjit_trace
        movt    r3, #:upper16:pjit_trace
        orr     r4, r0, #0x80000000
        REV_LE  r4, r4
        str     r4, [r3, r1]
        add     r1, r1, #4
        REV_LE  r4, lr
        str     r4, [r3, r1]
        add     r1, r1, #4
        movw    r4, #:lower16:pjit_trace_frz
        movt    r4, #:upper16:pjit_trace_frz
        ldrb    r4, [r4]
        sub     r1, r1, r4
        bic     r1, r1, #0x80000
        REV_LE  r1, r1
        str     r1, [r2]
        .endif
        ldr     r1, [r5, #CPU_FLUSH_REQ]        @ a guest write hit translated code (pjit_post_flush): both tiers are flushed by the block router, on its private stack, and it comes back here
        cmp     r1, #0
        movne   r1, #16                         @ blk.s BLK_STUB_FLUSH
        bne     pjit_blk_park
        ldrb    r1, [r5, #CPU_IRQ_FLAG_LO]      @ the latch model: a posted level that beats the SR mask is delivered here, at this boundary (the flag only brought us here)
        cmp     r1, #0
        beq     8f
        mov     r2, #0
        str     r2, [r5, #CPU_IRQ_FLAG]
        ldr     r2, [r5, #CPU_TAGS_BE]
        str     r2, [r5, #CPU_TAGS_GOTO]        @ the fast path is back
        ldrb    r1, [r5, #CPU_IRQ_LEVEL_LO]
        IRQ_VERIFY r1, r2, r3
        cmp     r1, #0
        beq     8f
        cmp     r1, #7
        beq     7f
        ldrb    r2, [r5, #CPU_SR]               @ the SR's high byte (big-endian in memory)
        and     r2, r2, #7
        cmp     r1, r2
        bls     8f
7:      REV_LE  r1, r0                          @ the guest resumes at the target after the handler returns
        str     r1, [r5, #CPU_IPC]
        b       pjit_irq_deliver
8:
9:
        tst     r0, #1
        bne     pjit_goto_odd
        ldr     r2, [r5, #CPU_XLAT]             @ the translate map: a megabyte whose entry is 0 is interpreted
        lsr     r1, r0, #20
        add     r2, r2, r1, lsl #1
        ldrh    r2, [r2]
        cmp     r2, #0
        beq     pjit_goto_interp
        ldr     r2, [r5, #CPU_TAGS]
        lsl     r1, r0, #(32 - DR_SPAN_BITS)    @ (0xFFF is not an ARM immediate: two shifts instead)
        lsr     r1, r1, #(32 - DR_LINE_BITS)    @ r1 = the line: guest bits 18:7
        add     r2, r2, r1, lsl #1
        ldrh    r2, [r2]
        lsr     r3, r0, #DR_TAG_SHIFT           @ r3 = this address's tag
        cmp     r2, r3
        bne     pjit_goto_miss
pjit_goto_hit:                          @ r0 = the target, in a line that holds its code: its CLE may not have been entered yet
        ldr     r2, [r5, #CPU_CACHE_DATA]
        lsl     r1, r0, #(32 - DR_SPAN_BITS)
        lsr     r1, r1, #(32 - DR_SPAN_BITS - DR_G2H_)    @ (guest & (2^19 - 1)) << DR_G2H_
        add     r2, r2, r1                      @ r2 = the target's slot
        movw    r3, #:lower16:pjit_cle_tags
        movt    r3, #:upper16:pjit_cle_tags
        lsr     r1, r1, #DR_CLE_HSHIFT_
        add     r3, r3, r1, lsl #1
        ldrh    r3, [r3]                        @ its CLE's tag
        cmp     r3, r0, lsr #DR_TAG_SHIFT
        bne     pjit_goto_fill                  @ not valid: it becomes cold words and the target is translated now (the fill flushes the CLE with what it writes)
        UNMASK  r0, r3
        ldr     r1, [r5, #CPU_JMP_CPSR]
        SETEND_BE
        msr     cpsr_f, r1
        bx      r2

pjit_goto_interp:                       @ below the threshold: the interpreter, PC = r0
        ldr     r1, [r5, #CPU_JMP_CPSR]
        ldr     lr, [r5, #CPU_PREFETCH_HOOK]    @ pjit_prefetch, or its interrupt-window twin
        UNMASK  r2, r3
        SETEND_BE
        str     r0, [r5, #CPU_IPC]
        msr     cpsr_f, r1
        bx      lr                              @ through the hook (lr = cpu->prefetch_hook, which ends in pjit_prefetch): the first instruction of a handler is counted / polled too

pjit_goto_odd:                          @ an odd PC: address error on the fetch
        REV_LE  r4, r0                          @ the frame's PC is the odd target; r0 stays the fault address
        str     r4, [r5, #CPU_IPC]
        mov     r1, #1
        str     r1, [r5, #S_FLAG]               @ tell the exception entry r4 already holds the PC
        ldr     r2, [r5, #CPU_JMP_CPSR]
        mov     r1, #0x18                       @ program space, read
        SETEND_BE
        msr     cpsr_f, r2
        svc     #VEC_ADDRESSERR

pjit_goto_promote:                      @ (E=BE, flags live) r0 = target, lr = its counter entry: the count restarts (marked: this target has been promoted), the block router builds / finds the block and enters it
        ldr     r2, [lr, #4]
        ubfx    r1, r2, #(PJIT_TIER_TB + 1), #1 @ promoted before?
        mov     r2, #PJIT_TIER_MARK
        str     r2, [lr, #4]
pjit_goto_promote_r1:                   @ r0 = target, r1 = 1 when it had a block before (its count is already restarted)
        add     r1, r1, r1                      @ blk.s: BLK_STUB_PROMOTE -- a forced translation, nothing to link: 8, or 12 for a target that had a block before (a rebuild, for the thrash guard)
        add     r1, r1, r1
        add     r1, r1, #8
        b       pjit_blk_go

pjit_goto_miss:                         @ r0 = target, r1 = line, r3 = tag: claim the line
        ldrh    r2, [r0]                        @ a jump-table vector (JMP abs.L: a library's) is followed, never translated: translating it would write-protect the page, and the
        MOVW_G16 r4, 0x4EF9                 @ library's data beside it would fault on every write; read every time, a vector SetFunction patches needs nothing. (0x4EF9 read
        cmp     r2, r4                          @ little-endian; r4 is free)
        bne     1f
        ldrh    r2, [r0, #2]
        ldrh    r4, [r0, #4]
        REV16_LE        r2, r2
        REV16_LE        r4, r4
        orr     r2, r4, r2, lsl #16             @ the vector's target
        cmp     r2, r0
        movne   r0, r2                          @ (a vector to itself is translated: the guest loops there, and the router polls for interrupts)
        bne     pjit_goto_parked
1:      ldr     r2, [r5, #CPU_CODEBITS]         @ write detection (pjit_platform_code): a 128-byte line that is not registered yet is announced to the platform before its first translation
        cmp     r2, #0
        beq     2f
        ldr     r4, [r5, #CPU_XLAT]
        lsr     r1, r0, #20
        add     r4, r4, r1, lsl #1
        ldrh    r4, [r4]                        @ 1 + the tracked megabyte (0: not tracked)
        cmp     r4, #0
        beq     2f
        sub     r4, r4, #1
        lsl     r4, r4, #20
        bfi     r4, r0, #0, #20                 @ r4 = the tracked offset of the target
        lsr     r1, r4, #12
        add     r2, r2, r1, lsl #2              @ the bitmap word of this 4 KB (32 lines of 128 bytes)
        ubfx    r1, r4, #7, #5
        ldr     r2, [r2]
        lsr     r2, r2, r1
        tst     r2, #1
        moveq   r1, #20                         @ not registered (bit clear): blk.s BLK_STUB_CODE (the block router calls the platform on its private stack and gives the guest back here)
        beq     pjit_blk_park
2:      UNMASK  r1, r2
        mov     r1, #2                          @ the fill claims the line first
        b       fill_park

@ ---- single-stepping: the interpreter, then back into the cache -----------------
@ The interpreted instruction's own `bx lr` lands here, with r4 = the next PC.
        .global pjit_resume
        .type   pjit_resume, %function
pjit_resume:
        ldr     r0, [r5, #CPU_IPC]
        b       pjit_goto

        .section        .text.cold,"ax",%progbits         @ the fill's entry (not hot: its size must not move the cores below, whose placement matters to the branch predictor)
pjit_goto_fill:                         @ (E=LE, parked) r2 = the target's slot, in a CLE that is not valid yet
        UNMASK  r1, r3
        mov     r0, r2
        mov     r1, #1                          @ the fill makes the CLE valid first
        b       fill_park

@ ---- the fill's entry -----------------------------------------------------------
@ Entered by `bl` from a cold word: lr = that word + 4, E=BE, flags live; r0-r4 are free (they are scratch between guest instructions), r5-r13 are not.
@ pjit_fill_c (pjit/slotfill.c) runs on the block router's private stack with A0-A7 parked where the block router parks them (the two never nest), and
@ leaves through pjit_fill_done with the host address to run, or the guest address | 1 of an instruction the interpreter takes.
        .global pjit_fill
        .type   pjit_fill, %function
pjit_fill:
        mrs     r0, cpsr
        SETEND_LE
        str     r0, [r5, #CPU_JMP_CPSR]
        sub     r0, lr, #4                      @ the cold word, a slot's first word
        mov     r1, #0
fill_park:                              @ (E=LE, the guest's flags parked) r0, r1 = pjit_fill_c's arguments
        movw    r3, #:lower16:pjit_blk
        movt    r3, #:upper16:pjit_blk
        add     r2, r3, #BLK_PARK
        stmia   r2, {r6-r13}                    @ A0-A7
        ldr     sp, [r3, #BLK_STACK]
        b       pjit_fill_c                     @ (it does not return)

        .global pjit_fill_done
        .type   pjit_fill_done, %function
pjit_fill_done:                         @ (from pjit_fill_c) r0 = what to run
        movw    r6, #:lower16:(pjit_blk + BLK_PARK)
        movt    r6, #:upper16:(pjit_blk + BLK_PARK)
        ldmia   r6, {r6-r13}
        ldr     r1, [r5, #CPU_JMP_CPSR]
        tst     r0, #1
        bne     1f
        SETEND_BE
        msr     cpsr_f, r1
        bx      r0                              @ run what was just translated
1:      bic     r4, r0, #1                      @ the entry instruction could not be translated: interpret it, then come back (lr = pjit_resume)
        movw    lr, #:lower16:pjit_resume
        movt    lr, #:upper16:pjit_resume
        SETEND_BE
        str     r4, [r5, #CPU_IPC]
        msr     cpsr_f, r1
        b       pjit_prefetch

        .text

@ ---- the cores cached code branches into ---------------------------------------------
@ Called by a `b<cc>` from a DRSR body that itself was reached by `bl` from the cache:
@ lr = the end of the instruction in the cache, so HOST2GUEST_BE(lr) is the guest PC just
@ past it; r1 holds the displacement/target the leader or the prefix built.
        .macro  CORE_ENTER
        add     r0, lr, #(DR_SLOT_BYTES_ - 1)   @ lr is somewhere in the last slot of the instruction's span (see slotfill.c: the `bl` floats
        bic     r0, r0, #(DR_SLOT_BYTES_ - 1)   @ there to spread over the branch target buffer): round it up to the next instruction.
                                                @ (lr itself stays as it is: the hardware return stack holds it, so a later `bx lr` predicts)
        HOST2GUEST_BE r0, r2, r3                @ r0 = the next instruction's guest address
        .endm

@ push r0 (a return address) on the guest stack: A7 is the real SP, memory is big-endian
        .macro  PUSH_R0
        str     r0, [sp, #-4]!
        .endm


        .balign 64                       @ (hot core: its address, and so its branch target buffer sets, must not depend on what precedes it)
        .global pjit_d_bra
pjit_d_bra:                             @ taken Bcc/BRA: the displacement (-2 for the .W form) is in r1
        CORE_ENTER
        add     r0, r0, r1
        b       pjit_goto

        .macro  BRANCH_TARGET                    @ r0 = the guest target of the `b target` word at lr (instruction words are little-endian: E=BE reads them swapped)
        ldr     r0, [lr]
        rev     r0, r0
        lsl     r0, r0, #8
        add     r0, lr, r0, asr #6
        add     r0, r0, #8                      @ the host target
        HOST2GUEST_BE r0, r2, r3
        .endm

@ The index of a (d8,PC,Xn) in a D register of cpu_t, for 2-word slots (ea_d8pc): rd += Dn (long) or its sign-extended low word, one 16-byte entry per
@ rd (r1, r2), size (word, long) and n (0-7). Clobbers r0; flags untouched.
        .balign 64
        .global pjit_pcx
pjit_pcx:
        .irp    rd, 1, 2
        .irp    long, 0, 1
        .irp    n, 0, 1, 2, 3, 4, 5, 6, 7
        .if     \long
        ldr     r0, [r5, #-(64 - 4 * \n)]
        .else
        ldrsh   r0, [r5, #-(62 - 4 * \n)]
        .endif
        add     r\rd, r\rd, r0
        bx      lr
        nop
        .endr
        .endr
        .endr


        .if     PJIT_TIER_ON
@ A backward branch in a tiered build (slotfill.c, bcc_host): `bl<cc> pjit_d_bcount ; b<cc> target`, so lr = the `b<cc> target` word, and the branch's own count
@ is the byte of pjit_bcount that lr's slot hashes to. The TIER_T-th taken edge promotes the target; a posted interrupt level sends the transfer to the router's
@ slow path, which polls and delivers. Otherwise the core returns to the branch. Flags untouched.
        .if     PJIT_TIER_TB > 6
        .error  "a backward branch counts in a byte: PJIT_TIER_T must be 64 or less"
        .endif
        .balign 64
        .global pjit_d_bcount
pjit_d_bcount:
        movw    r2, #:lower16:pjit_bcount
        movt    r2, #:upper16:pjit_bcount
        ubfx    r1, lr, #DR_SLOT_SHIFT_, #12
        add     r2, r2, r1
        ldrb    r0, [r2]
        add     r0, r0, #1
        strb    r0, [r2]
        ubfx    r0, r0, #PJIT_TIER_TB, #1
        ldrb    r3, [r5, #CPU_IRQ_FLAG_LO]
        orr     r0, r0, r3, lsl #1
        add     pc, pc, r0, lsl #2
        nop
        bx      lr
        b       1f                              @ promote
        b       2f                              @ a posted interrupt level
        b       2f
1:      ldrb    r1, [r2]
        ubfx    r1, r1, #(PJIT_TIER_TB + 1), #1 @ promoted before?
        mov     r3, #PJIT_TIER_MARK
        strb    r3, [r2]                        @ the count restarts, marked
        BRANCH_TARGET
        b       pjit_goto_promote_r1
2:      BRANCH_TARGET
        b       pjit_goto_slow
        .endif

@ RTS (cached): r0 = the guest return address just popped. A lookup by that address (pjit_goto's fast path) whose hit ends in `bx lr`, so the
@ hardware return stack, pushed by the call's `bl`, predicts it; no state besides the cache itself. A miss, an odd address or a latched interrupt go
@ to the router. Flag-free (the guest's flags are live).
        .balign 64                       @ (hot core: its address, and so its branch target buffer sets, must not depend on what precedes it)
        .global pjit_rts_fast
pjit_rts_fast:
        ldr     r2, [r5, #CPU_TAGS_GOTO]
        ubfx    r1, r0, #4, #(DR_SPAN_BITS - 4) @ the CLE
        add     r2, r2, r1, lsl #1
        ldrh    r2, [r2]
        ubfx    r3, r0, #0, #DR_SPAN_BITS
        REV16_LE        r2, r2
        eor     r2, r2, r0, lsr #DR_TAG_SHIFT
        and     r1, r0, #1
        orr     r2, r2, r1
        ldr     lr, [r5, #CPU_CACHE_BE]
        usat    r2, #1, r2
        add     lr, lr, r3, lsl #DR_G2H_
        add     pc, pc, r2, lsl #2              @ pc reads as .+8: the entry below the nop
        nop
        bx      lr
        b       pjit_goto_slow

        .balign 64                       @ (hot core: its address, and so its branch target buffer sets, must not depend on what precedes it)
        .global pjit_d_bsr
pjit_d_bsr:                             @ BSR.B: displacement in r1, measured from the next instruction
        CORE_ENTER
        PUSH_R0
        add     r0, r0, r1
        b       pjit_goto

        .balign 64                       @ (hot core: its address, and so its branch target buffer sets, must not depend on what precedes it)
        .global pjit_d_bsr2p
pjit_d_bsr2p:                           @ BSR.W: displacement from the extension word, 2 bytes back
        CORE_ENTER
        PUSH_R0
        add     r0, r0, r1
        sub     r0, r0, #2
        b       pjit_goto

        .balign 64                       @ (hot core: its address, and so its branch target buffer sets, must not depend on what precedes it)
        .global pjit_d_jsr
pjit_d_jsr:                             @ JSR: the target is in r1
        CORE_ENTER
        PUSH_R0
        mov     r0, r1
        b       pjit_goto

        .ltorg

        .if     PJIT_TIER_ON
        .bss
        .global pjit_bcount
pjit_bcount:                            @ the counts of backward branches in 2-word slots (pjit_d_bcount), by the slot of their `b<cc>`, hashed
        .space  4096
        .endif
