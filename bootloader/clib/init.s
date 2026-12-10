@******************************************************************************
@
@ init.S - Init code routines
@
@******************************************************************************
@
@ Copyright (C) 2010 Texas Instruments Incorporated - http://www.ti.com/
@
@
@  redistribution and use in source and binary forms, with or without
@  modification, are permitted provided that the following conditions
@  are met:
@
@    redistributions of source code must retain the above copyright
@    notice, this list of conditions and the following disclaimer.
@
@    redistributions in binary form must reproduce the above copyright
@    notice, this list of conditions and the following disclaimer in the
@    documentation and/or other materials provided with the
@    distribution.
@
@    neither the name of Texas Instruments Incorporated nor the names of
@    its contributors may be used to endorse or promote products derived
@    from this software without specific prior written permission.
@
@  this SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
@  "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
@  limited TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
@  a PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
@  owner OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
@  special, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
@  limited TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
@  data, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
@  theory OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
@  (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
@  of THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
@
@******************************************************************************

@****************************** Global Symbols*******************************
        .global Entry
        .global _stack_top
        .global _bss_start
        .global _bss_end
        .global start_boot

@************************ Internal Definitions ******************************
@
@ Define the stack sizes for different modes. The user/system mode will use
@ the rest of the total stack size
@
        .set  UND_STACK_SIZE, 0x8
        .set  ABT_STACK_SIZE, 0x8
        .set  FIQ_STACK_SIZE, 0x8
        .set  IRQ_STACK_SIZE, 0x1000
        .set  SVC_STACK_SIZE, 0x8

@
@ to set the mode bits in CPSR for different modes
@        
        .set  MODE_USR, 0x10            
        .set  MODE_FIQ, 0x11
        .set  MODE_IRQ, 0x12
        .set  MODE_SVC, 0x13
        .set  MODE_ABT, 0x17
        .set  MODE_UND, 0x1B
        .set  MODE_SYS, 0x1F            

        .equ  I_F_BIT, 0xC0               

@**************************** Code Seection ***********************************
        .text
        .section .startup

@
@ This code is assembled for ARM instructions
@
        .code 32

@ Protracted version of the interrupt table
Entry:
        b       Reset_Handler           /* Reset/Main Entry Point */
        ldr     pc, =Undef_Handler      /* 0x4  Undefined Instruction */
        ldr     pc, =SVC_Handler        /* 0x8  Software Interrupt */
        ldr     pc, =Prefetch_Handler   /* 0xC  Prefetch Abort */
        ldr     pc, =Abort_Handler      /* 0x10 Data Abort */
        b .                             /* 0x14 Reserved */
        ldr     pc, =IRQ_Handler        /* 0x18 IRQ (Regular IRQ)*/
        ldr     pc, =FIQ_Handler        /* 0x18 FIQ (Fast IRQ) */
        .word   0x474F4C42              /* 0x20 'BLOG' and the address of the console log (src/request.h), for a debugger */
        .word   console_log

@ Each of these will remain in SRAM and can be overridden by the
@ main application at a latter date and serve as stubs until then
Undef_Handler:
        bkpt
SVC_Handler:
        bkpt
Prefetch_Handler:
        bkpt
Abort_Handler:
        bkpt
IRQ_Handler:
        sub     lr, lr, #4
        stmfd   sp!, {r0-r3, r12, lr}
        bl      irq_dispatch
        ldmfd   sp!, {r0-r3, r12, pc}^
FIQ_Handler:
        bkpt
Default_Handler:
        bkpt

@******************************************************************************
@
@******************************************************************************
@
@ The reset handler sets up the stack pointers for all the modes. The FIQ and
@ Irq shall be disabled during this. Then clears the BSS section, enters the  
@ main function. 

Reset_Handler:
@
@ How the bootloader was started: r0 = JTAG_MAGIC and r1 from a debugger (src/request.h), r0 = the boot parameters from the ROM
@
        ldr   r2, =jtag_entry
        stmia r2, {r0, r1}
@
@ Set up the Vector Base Address Regsiter
@
        sub   r0, r0, r0
        mcr   p15, 0, r0, c1, c0, 0
        ldr   r0, =Entry
        ldr   lr, =end                        @ init lr to avoid errmsg on gdb      
        mcr   p15, 0, r0, c12, c0, 0          @ Write VBAR Register
@
@ Set up the Stack for Undefined mode
@
        ldr   r0, =_stack_top                 @ Read the stack address
        msr   cpsr_c, #MODE_UND|I_F_BIT       @ switch to undef  mode
        mov   sp,r0                           @ write the stack pointer
        sub   r0, r0, #UND_STACK_SIZE         @ give stack space
@
@ Set up the Stack for abort mode
@        
        msr   cpsr_c, #MODE_ABT|I_F_BIT       @ Change to abort mode
        mov   sp, r0                          @ write the stack pointer
        sub   r0,r0, #ABT_STACK_SIZE          @ give stack space
@
@ Set up the Stack for FIQ mode
@       
        msr   cpsr_c, #MODE_FIQ|I_F_BIT       @ change to FIQ mode
        mov   sp,r0                           @ write the stack pointer
        sub   r0,r0, #FIQ_STACK_SIZE          @ give stack space
@
@ Set up the Stack for IRQ mode
@       
        msr   cpsr_c, #MODE_IRQ|I_F_BIT       @ change to IRQ mode
        mov   sp,r0                           @ write the stack pointer
        sub   r0,r0, #IRQ_STACK_SIZE          @ give stack space
@
@ Set up the Stack for SVC (Supervisor) mode
@        
        @ msr   cpsr_c, #MODE_SVC|I_F_BIT       @ change to SVC mode
        @ mov   sp,r0                           @ write the stack pointer
        @ sub   r0,r0, #SVC_STACK_SIZE          @ give stack space
@
@ Set up the Stack for System mode
@      
        msr   cpsr_c, #MODE_SYS|I_F_BIT       @ change to system mode
        mov   sp,r0                           @ write the stack pointer
@
@ Invalidate the caches (every level) before they are switched on: a reset clears them, but a debugger that loads this image after
@ something else ran leaves that program's lines in them, at the same addresses
@
        bl      CP15ICacheFlush
        bl      CP15DCacheFlush
@
@ Invalidate and Enable Branch Prediction  
@ Invalidate cache and Enable Branch Prediction 
@ Allow unaligned access, effective only when MMU is enabled
@ Enable both instruction and data caches and L2 cache
@
        mov     r0, #0
        mcr     p15, #0, r0, c7, c5, #6
        isb
        mrc     p15, #0, r0, c1, c0, #0
        orr     r0, r0, #0x000004
        orr     r0, r0, #0x001800
        orr     r0, r0, #0x400000
        bic     r0, r0, #0x000002
        mcr     p15, #0, r0, c1, c0, #0
        isb
        mov     r0, #2
        mrc     p15, #0, r1, c1, c0, #1
        orr     r0,  r0, r1
        mcr     p15, #0, r0, c1, c0, #1
        dsb
        isb

@
@ Enable Neon/VFP Co-Processor
@
        mrc     p15, #0, r1, c1, c0, #2           @ r1 = Access Control Register
        orr     r1, r1, #(0xf << 20)              @ enable full access for p10,11
        mcr     p15, #0, r1, c1, c0, #2           @ Access Control Register = r1
        mov     r1, #0
        mcr     p15, #0, r1, c7, c5, #4           @ flush prefetch buffer
        mov     r0,#0x40000000
        fmxr    FPEXC, r0                        @ Set Neon/VFP Enable bit

@
@ Disable the watchdog
@
        ldr     r0, =0x44E35000                   @@ load SOC_WDT_1_REGS
        ldr     r1, =0xAAAA
        str     r1, [r0, #0x48]                   @@ store 0xaaaa to WDT_WSPR
1:      ldr     r1, [r0, #0x34]                   @@ loop until WDT_WWPS is 0
        cmp     r1, #0x0
        bne     1b
        ldr     r1, =0x5555
        str     r1, [r0, #0x48]                   @@ store 0x5555 to WDT_WSPR
2:      ldr     r1, [r0, #0x34]                   @@ loop until WDT_WWPS is 0
        cmp     r1, #0x0
        bne     2b
@
@ Clear the BSS section here
@
        ldr     r4, =_bss_start                 @ Start address of BSS
        ldr     r9, =_bss_end                   @ End address of BSS
        mov     r5, #0  
        mov     r6, #0  
        mov     r7, #0  
        mov     r8, #0  
        b       2f
1:      stmia   r4!, {r5-r8}                    @ Clear four words in BSS (the base register must not be in the list: r4 itself was stored as the first of five words)
2:      cmp     r4, r9
        blo     1b                              @ Clear till BSS end
@
@ Enter the main function. 
@
        // Initialize stdlib
        @ ldr     r0,=_init
        @ blx     r0

        // Enter main program
        ldr     r0, =main
        blx     r0
 
end:
1:      nop
        b       1b

@ End of the file
@
        .end
    
