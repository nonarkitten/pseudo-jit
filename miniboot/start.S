@ start.S -- the bootloader's entry, vectors and stacks (docs/buffee/BOOT_STAGES.md).
@
@ The ROM starts the image at 0x402F0400 with everything above 0x4030B800 its own stack, vectors and variables. The bootloader's place is the top 16 KB of the
@ on-chip RAM, from 0x4030C000 (BOOT_PA), over the ROM's area, which nothing needs any more; the first instructions copy the image there and go on in the
@ copy, leaving 0x402F0400-0x4030BFFF to the runtime. The image starts with the vector table, so its IRQ entry sits at 0x4030C018: window offset 0x1C018
@ (window.h), the address a later stage's own IRQ vector branches to.
@
@ All of the bootloader is position-independent: it runs at its physical address with the MMU off and, under a later stage, wherever that stage maps the
@ window. Addresses come from the PC (adr, pcrel), never from a literal holding a link-time address.
@
@ The IRQ entry is the UART service's (service.c). The FIQ cannot be used: on a GP AM335x the first FIQ never reaches the vector, and the board stops until
@ the watchdog resets it. The entry reads the interrupt controller: interrupt 72 (UART0) is served here on the bootloader's own stack; any other goes on to
@ the handler the running stage put in handoff.irq_next, with r0-r3, r12, lr, sp and the SPSR as the exception left them.
@
@ Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
@ Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).

#include "handoff.h"

        .equ    BOOT_PA, 0x4030C000
        .equ    INTC_PA, 0x48200000
        .equ    INTC_WIN, 0x4D000       @ window.h: WIN_INTC
        .equ    INTC_SIR_IRQ, 0x40      @ the active interrupt (bits 31-7 set: spurious)
        .equ    INTC_CONTROL, 0x48

@ reg = the address of sym in the mapping the code runs in
        .macro  pcrel reg, sym
        ldr     \reg, .Lo\@
.La\@:  add     \reg, pc, \reg
        b       .Lb\@
.Lo\@:  .word   \sym - (.La\@ + 8)
.Lb\@:
        .endm

        .syntax unified
        .arm
        .section .vectors, "ax"
        .global _start
_start:
        b       entry                   @ reset, and the ROM's entry
        b       trap                    @ undefined instruction
        b       trap                    @ SVC
        b       trap                    @ prefetch abort
        b       trap                    @ data abort
        b       trap                    @ (unused)
        b       irq_entry               @ IRQ: the UART service, then the running stage's handler
        b       trap                    @ FIQ: none
entry:
        cpsid   if
        adr     r0, _start              @ where the ROM put us
        ldr     r1, =BOOT_PA
        cmp     r0, r1
        beq     2f
        pcrel   r2, __image_end
        sub     r2, r2, r0              @ the image's length
        add     r2, r1, r2
1:      ldr     r3, [r0], #4            @ copy the image (no stack: the ROM's lies in the destination)
        str     r3, [r1], #4
        cmp     r1, r2
        blo     1b
        mov     r0, #0
        mcr     p15, 0, r0, c7, c5, 0   @ invalidate the instruction cache: the ROM may have left it on
        dsb
        isb
        ldr     r1, =BOOT_PA
        add     r1, r1, #(copied - _start)
        bx      r1
2:
copied:
        adr     r0, _start
        mcr     p15, 0, r0, c12, c0, 0  @ VBAR: our vectors (the ROM's RAM vectors were in what the copy overwrote)
        mrc     p15, 0, r0, c1, c0, 0
        bic     r0, r0, #(1 << 13)      @ SCTLR.V = 0: vectors at VBAR
        mcr     p15, 0, r0, c1, c0, 0
        isb
        pcrel   r0, __exc_stack_top
        cps     #0x11                   @ FIQ
        mov     sp, r0
        cps     #0x12                   @ IRQ
        mov     sp, r0
        cps     #0x17                   @ abort
        mov     sp, r0
        cps     #0x1B                   @ undefined
        mov     sp, r0
        cps     #0x13                   @ supervisor: main
        pcrel   sp, __svc_stack_top
        pcrel   r0, __bss_start
        pcrel   r1, __bss_end
        mov     r2, #0
3:      cmp     r0, r1
        strlo   r2, [r0], #4
        blo     3b
        bl      main
        b       trap

@ an exception the bootloader does not expect: a reset of the board, which comes back here
trap:
        cpsid   if
        blx     board_reset             @ (Thumb, never returns; blx, not b: a b to Thumb code needs a veneer, which holds an absolute address)

@ IRQ. The words pushed here go on whatever IRQ stack the running stage set; the service itself runs on the bootloader's.
irq_entry:
        sub     lr, lr, #4
        push    {r0-r3, r12, lr}
        pcrel   r1, handoff
        ldr     r0, [r1, #HANDOFF_AT_WINDOW]
        cmp     r0, #0
        ldreq   r0, =INTC_PA
        addne   r0, r0, #INTC_WIN       @ the interrupt controller, physical or in the window
        ldr     r2, [r0, #INTC_SIR_IRQ]
        cmp     r2, #72
        bne     1f
        mov     r1, sp
        pcrel   sp, __irq_stack_top
        push    {r1, lr}
        bl      uart_service            @ (it acknowledges the interrupt)
        pop     {r1, lr}
        mov     sp, r1
        ldm     sp!, {r0-r3, r12, pc}^
1:      ldr     r2, [r1, #HANDOFF_AT_IRQ_NEXT]
        cmp     r2, #0
        beq     2f
        ldr     lr, [sp, #20]
        add     lr, lr, #4              @ lr as the exception left it
        str     r2, [sp, #20]
        pop     {r0-r3, r12, pc}        @ into the stage's handler, still in IRQ mode
2:      mov     r1, #1                  @ no handler: acknowledge (the bootloader unmasks nothing else)
        str     r1, [r0, #INTC_CONTROL]
        ldm     sp!, {r0-r3, r12, pc}^

        .ltorg
