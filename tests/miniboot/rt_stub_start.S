@ rt_stub_start.S -- the stand-in runtime's entry (r0: the handoff, MMU off), its vectors, and the switch to its mapping (rt_stub.c).
@
@ Its IRQ vector goes to the bootloader's IRQ entry through the window, which hands every IRQ but the UART's on to stub_irq through handoff.irq_next.
@ Every other exception reports itself (stub_fault) and waits for the watchdog.
@
@ Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
@ Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
        .syntax unified
        .arm
        .section .text.start, "ax"
        .global _start
_start:
        cpsid   i
        ldr     sp, =__svc_stack_top
        ldr     r1, =__bss_start
        ldr     r2, =__bss_end
        mov     r3, #0
1:      cmp     r1, r2
        strlo   r3, [r1], #4
        blo     1b
        b       stub_main

        .text
        .align  5
stub_vectors:
        b       .                       @ (reset: not taken)
        ldr     pc, =f_und
        ldr     pc, =f_svc
        ldr     pc, =f_pabt
        ldr     pc, =f_dabt
        b       .
        ldr     pc, =0x1FF1C018         @ IRQ: the bootloader's entry, window offset 0x1C018 at WINDOW_VA
        b       .

f_und:  mov     r0, #1
        b       fault
f_svc:  mov     r0, #2
        b       fault
f_pabt: mov     r0, #3
        mrc     p15, 0, r2, c6, c0, 2   @ IFAR
        mrc     p15, 0, r3, c5, c0, 1   @ IFSR
        b       fault1
f_dabt: mov     r0, #4
        mrc     p15, 0, r2, c6, c0, 0   @ DFAR
        mrc     p15, 0, r3, c5, c0, 0   @ DFSR
        b       fault1
fault:  mov     r2, #0
        mov     r3, #0
fault1: mov     r1, lr
        ldr     sp, =__exc_stack_top
        b       stub_fault

@ stub_mmu_on(l1): the stacks of the exception modes, the vectors, and the MMU with the table at l1 (IRQs masked; caches left as they are)
        .global stub_mmu_on
stub_mmu_on:
        mrs     r3, cpsr
        cps     #0x12                   @ IRQ: its own stack (the words the bootloader's entry pushes go here)
        ldr     sp, =__irq_stack_top
        cps     #0x17
        ldr     sp, =__exc_stack_top
        cps     #0x1B
        ldr     sp, =__exc_stack_top
        msr     cpsr_c, r3
        ldr     r1, =stub_vectors
        mcr     p15, 0, r1, c12, c0, 0  @ VBAR
        mov     r1, #0
        mcr     p15, 0, r1, c2, c0, 2   @ TTBCR: TTBR0 for everything
        mcr     p15, 0, r0, c2, c0, 0   @ TTBR0
        ldr     r1, =0x55555555
        mcr     p15, 0, r1, c3, c0, 0   @ DACR: every domain a client
        mov     r1, #0
        mcr     p15, 0, r1, c8, c7, 0   @ TLBIALL
        mcr     p15, 0, r1, c7, c5, 6   @ BPIALL
        dsb
        isb
        mrc     p15, 0, r1, c1, c0, 0
        orr     r1, r1, #1              @ M
        bic     r1, r1, #(1 << 13)      @ V = 0: vectors at VBAR
        mcr     p15, 0, r1, c1, c0, 0
        isb
        bx      lr

        .global stub_irq
stub_irq:
        sub     lr, lr, #4
        push    {r0-r3, r12, lr}
        bl      stub_tick
        ldm     sp!, {r0-r3, r12, pc}^

        .ltorg
