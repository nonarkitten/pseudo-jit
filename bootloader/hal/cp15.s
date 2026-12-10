@******************************************************************************
@
@ cp15.S - CP15 coprocesser configuration APIs
@
@******************************************************************************
@
@ Copyright (C) 2010 Texas Instruments Incorporated - http://www.ti.com/
@
@
@  Redistribution and use in source and binary forms, with or without
@  modification, are permitted provided that the following conditions
@  are met:
@
@    Redistributions of source code must retain the above copyright
@    notice, this list of conditions and the following disclaimer.
@
@    Redistributions in binary form must reproduce the above copyright
@    notice, this list of conditions and the following disclaimer in the
@    documentation and/or other materials provided with the
@    distribution.
@
@    Neither the name of Texas Instruments Incorporated nor the names of
@    its contributors may be used to endorse or promote products derived
@    from this software without specific prior written permission.
@
@  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
@  "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
@  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
@  A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
@  OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
@  SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
@  LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
@  DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
@  THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
@  (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
@  OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
@
@******************************************************************************

@****************************** Global Symbols*********************************
        .global CP15ICacheDisable
        .global CP15DCacheDisable
        .global CP15ICacheEnable
        .global CP15DCacheEnable
        .global CP15ICacheFlush
        .global CP15DCacheCleanFlush
        .global CP15DCacheClean
        .global CP15DCacheFlush
        .global CP15DCacheCleanBuff
        .global CP15DCacheCleanFlushBuff
        .global CP15DCacheFlushBuff
        .global CP15ICacheFlushBuff
        .global CP15Ttb0Set
        .global CP15TlbInvalidate
        .global CP15MMUDisable
        .global CP15MMUEnable
        .global CP15VectorBaseAddrSet
        .global CP15BranchPredictorInvalidate
        .global CP15BranchPredictionEnable
        .global CP15BranchPredictionDisable
        .global CP15DomainAccessClientSet
        .global CP15ControlFeatureDisable
        .global CP15ControlFeatureEnable
        .global CP15TtbCtlTtb0Config
        .global CP15AuxControlFeatureEnable
        .global CP15AuxControlFeatureDisable
        .global CP15MainIdPrimPartNumGet

@**************************** Code section ************************************
        .text

        @ This code is assembled for ARM instructions
        .code 32


@*****************************************************************************
@ This API disable the Instruction cache.
@*****************************************************************************
CP15ICacheDisable:
        push    {lr}
        mrc     p15, #0, r0, c1, c0, #0
        bic     r0,  r0, #0x00001000
        mcr     p15, #0, r0, c1, c0, #0
        bl      CP15ICacheFlush
        pop     {lr}
        bx      lr

@*****************************************************************************
@ This API disable the Data cache.
@*****************************************************************************
CP15DCacheDisable:
        push    {r4-r11, lr}
        mrc     p15, #0, r0, c1, c0, #0
        bic     r0,  r0, #0x00000004
        mcr     p15, #0, r0, c1, c0, #0
        bl      CP15DCacheCleanFlush
        pop     {r4-r11, lr}
        bx      lr

@*****************************************************************************
@ This API enables I-cache
@*****************************************************************************
CP15ICacheEnable:
        mrc     p15, #0, r0, c1, c0, #0
        orr     r0,  r0, #0x00001000
        mcr     p15, #0, r0, c1, c0, #0 
        bx      lr

@*****************************************************************************
@ This API enable the Data cache.
@*****************************************************************************
CP15DCacheEnable:
        mrc     p15, #0, r0, c1, c0, #0 
        orr     r0,  r0, #0x00000004
        mcr     p15, #0, r0, c1, c0, #0
        bx      lr

@*****************************************************************************
@ This API Invalidates the entire Data/Unified Cache
@*****************************************************************************
CP15DCacheFlush:
        push    {r4-r11}
        dmb
        mrc     p15, #1, r0, c0, c0, #1  @ Read CLID register
        ands    r3, r0, #0x7000000       @ Get Level of Coherency
        mov     r3, r3, lsr #23
        beq     ffinished
        mov     r10, #0
floop1:
        add     r2, r10, r10, lsr #1
        mov     r1, r0, lsr r2
        and     r1, r1, #7
        cmp     r1, #2
        blt     fskip
        mcr     p15, #2, r10, c0, c0, #0
        isb
        mrc     p15, #1, r1, c0, c0, #0
        and     r2, r1, #7
        add     r2, r2, #4
        ldr     r4, _FLD_MAX_WAY
        ands    r4, r4, r1, lsr #3
        clz     r5, r4
        ldr     r7, _FLD_MAX_IDX
        ands    r7, r7, r1, lsr #13
floop2:
        mov     r9, r4
floop3:
        orr     r11, r10, r9, lsl r5
        orr     r11, r11, r7, lsl r2
        mcr     p15, #0, r11, c7, c6, #2
        subs    r9, r9, #1
        bge     floop3
        subs    r7, r7, #1
        bge     floop2
fskip:
        add     r10, r10, #2
        cmp     r3, r10
        bgt     floop1

ffinished:
        dsb
        isb
        pop     {r4-r11}
        bx      lr


@*****************************************************************************
@ This API cleans the entire D Cache to PoC
@*****************************************************************************
CP15DCacheClean:
        push    {r4-r11}
        dmb
        mrc     p15, #1, r0, c0, c0, #1  @ Read CLID register
        ands    r3, r0, #0x7000000       @ Get Level of Coherency
        mov     r3, r3, lsr #23
        beq     cfinished
        mov     r10, #0
cloop1:
        add     r2, r10, r10, lsr #1
        mov     r1, r0, lsr r2
        and     r1, r1, #7
        cmp     r1, #2
        blt     cskip
        mcr     p15, #2, r10, c0, c0, #0
        isb
        mrc     p15, #1, r1, c0, c0, #0
        and     r2, r1, #7
        add     r2, r2, #4
        ldr     r4, _FLD_MAX_WAY
        ands    r4, r4, r1, lsr #3
        clz     r5, r4
        ldr     r7, _FLD_MAX_IDX
        ands    r7, r7, r1, lsr #13
cloop2:
        mov     r9, r4
cloop3:
        orr     r11, r10, r9, lsl r5
        orr     r11, r11, r7, lsl r2
        mcr     p15, #0, r11, c7, c10, #2
        subs    r9, r9, #1
        bge     cloop3
        subs    r7, r7, #1
        bge     cloop2
cskip:
        add     r10, r10, #2
        cmp     r3, r10
        bgt     cloop1

cfinished:
        dsb
        isb
        pop     {r4-r11}
        bx      lr

@*****************************************************************************
@ This API cleans and invalidates the entire D Cache to PoC
@*****************************************************************************
CP15DCacheCleanFlush:
        push    {r4-r11} 
        dmb
        mrc     p15, #1, r0, c0, c0, #1  @ Read CLID register
        ands    r3, r0, #0x7000000       @ Get Level of Coherency
        mov     r3, r3, lsr #23  
        beq     finished  
        mov     r10, #0 
loop1:
        add     r2, r10, r10, lsr #1 
        mov     r1, r0, lsr r2
        and     r1, r1, #7 
        cmp     r1, #2  
        blt     skip 
        mcr     p15, #2, r10, c0, c0, #0 
        isb 
        mrc     p15, #1, r1, c0, c0, #0 
        and     r2, r1, #7 
        add     r2, r2, #4   
        ldr     r4, _FLD_MAX_WAY 
        ands    r4, r4, r1, lsr #3
        clz     r5, r4
        ldr     r7, _FLD_MAX_IDX
        ands    r7, r7, r1, lsr #13 
loop2:
        mov     r9, r4   
loop3:
        orr     r11, r10, r9, lsl r5  
        orr     r11, r11, r7, lsl r2 
        mcr     p15, #0, r11, c7, c14, #2 
        subs    r9, r9, #1 
        bge     loop3 
        subs    r7, r7, #1 
        bge     loop2 
skip: 
        add     r10, r10, #2 
        cmp     r3, r10 
        bgt     loop1 

finished:
        dsb
        isb                        
        pop     {r4-r11} 
        bx      lr

@*****************************************************************************
@ This API invalidates entire I Cache
@*****************************************************************************
CP15ICacheFlush:
        mov     r0, #0
        mcr     p15, #0, r0, c7, c5, #0
        dsb
        bx      lr

@*****************************************************************************
@ This API cleans the D-cache/Unified  lines corresponding to the buffer 
@ pointer upto the specified length to PoC.
@ r0 - Start Address 
@ r1 - Number of bytes to be cleaned
@*****************************************************************************
CP15DCacheCleanBuff:
        push    {r14}
        add     r14, r0, r1               @ Calculate the end address
        dmb
        mrc     p15, #0, r2, c0, c0, #1   @ Read Cache Type Register
        ubfx    r2, r2, #16, #4           @ Extract the DMinLine
        mov     r3, #2
        add     r3, r3, r2
        mov     r2, #1
        lsl     r2, r2, r3                @ Calculate the line size
        
        sub     r3, r2, #1                @ Calculate the mask
        bic     r0, r0, r3                @ Align to cache line boundary   
        tst     r3, r14
        bic     r14, r14, r3
        mcrne   p15, #0, r14, c7, c10, #1 @ Clean D/Unified to PoC by MVA

cleanloop:    
        mcr     p15, #0, r0 , c7, c10, #1 @ Clean D/Unified to PoC by MVA
        adds    r0, r0, r2                @ Go to next line
        cmp     r0, r14 
        blt     cleanloop
        
        pop     {r14}
        dsb
        bx      lr

@*****************************************************************************
@ This API cleans and invalidates the D-cache/Unified  lines corresponding to 
@ the buffer pointer upto the specified length to PoC.
@ r0 - Start Address 
@ r1 - Number of bytes to be cleaned and flushed
@*****************************************************************************
CP15DCacheCleanFlushBuff:
        push    {r14}
        add     r14, r0, r1               @ Calculate the end address
        dmb
        mrc     p15, #0, r2, c0, c0, #1   @ Read Cache Type Register
        ubfx    r2, r2, #16, #4           @ Extract the DMinLine
        mov     r3, #2
        add     r3, r3, r2
        mov     r2, #1
        lsl     r2, r2, r3                @ Calculate the line size
        
        sub     r3, r2, #1                @ Calculate the mask
        bic     r0, r0, r3                @ Align to cache line boundary   
        tst     r3, r14
        bic     r14, r14, r3
        mcrne   p15, #0, r14, c7, c14, #1 @ Clean and Flush D/U line to PoC

cleanflushloop:    
        mcr     p15, #0, r0 , c7, c14, #1 @ Clean and Flush D/U line to PoC 
        adds    r0, r0, r2                @ Go to next line
        cmp     r0, r14 
        blt     cleanflushloop
        
        pop     {r14}
        dsb
        bx      lr

@*****************************************************************************
@ This API invalidates the D-cache/Unified  lines corresponding to 
@ the buffer pointer upto the specified length to PoC.
@ r0 - Start Address 
@ r1 - Number of bytes to be flushed
@*****************************************************************************
CP15DCacheFlushBuff:
        push    {r14}
        add     r14, r0, r1               @ Calculate the end address
        dmb
        mrc     p15, #0, r2, c0, c0, #1   @ Read Cache Type Register
        ubfx    r2, r2, #16, #4           @ Extract the DMinLine
        mov     r3, #2
        add     r3, r3, r2
        mov     r2, #1
        lsl     r2, r2, r3                @ Calculate the line size
        
        sub     r3, r2, #1                @ Calculate the mask
        tst     r3, r0 
        bic     r0, r0, r3                @ Align to cache line boundary   
        mcrne   p15, #0, r0, c7, c14, #1  @ Clean and Flush D/U line to PoC 
        addne   r0, r0, r2
        tst     r3, r14 
        bic     r14, r14, r3              
        mcrne   p15, #0, r14, c7, c14, #1 @ Clean and Flush D/U line to PoC 
        b       dflushcmp

dflushloop:
        mcr     p15, #0, r0 , c7, c6, #1  @ Flush D/U line to PoC    
        adds    r0, r0, r2                @ Go to next line

dflushcmp:
        cmp     r0, r14
        blt     dflushloop
        pop     {r14}
        dsb
        bx      lr

@*****************************************************************************
@ This API invlidates I-cache lines from the star address till the length   
@ specified to PoU.
@ r0 - Start Address 
@ r1 - End Address (non-inclusive)
@*****************************************************************************
CP15ICacheFlushBuff:
        dmb
        mrc     p15, #0, r2, c0, c0, #1   @ Read Cache Type Register
        ubfx    r2, r2, #0, #4            @ Extract the DMinLine
        mov     r3, #2
        add     r3, r3, r2
        mov     r2, #1
        lsl     r2, r2, r3                @ Calculate the line size
        
        sub     r3, r2, #1                @ Calculate the mask
        bic     r0, r0, r3                @ Align to cache line boundary   
        tst     r3, r1
        bic     r1, r1, r3
        mcrne   p15, #0, r14, c7, c5, #1  @ Invalidate by MVA to PoU

iflushloop:    
        mcr     p15, #0, r0, c7, c5, #1   @ Invalidate by MVA to PoU
        adds    r0, r0, r2                @ Go to next line
        cmp     r0, r1 
        blt     iflushloop
        
        dsb
        bx      lr

@*****************************************************************************
@ Sets TTB0 Register
@ r0 - Translation Table Base Address
@*****************************************************************************
CP15Ttb0Set:
        mcr     p15, #0, r0, c2, c0, #0
        dmb
        bx      lr

@*****************************************************************************
@ This API Invalidates the TLB
@*****************************************************************************
CP15TlbInvalidate:
        mcr     p15, #0, r0, c8, c7, #0    @ r0 value will be ignored
        dsb
        bx      lr

@*****************************************************************************
@ This API Disables MMU. 
@*****************************************************************************
CP15MMUDisable:
        mcr     p15, #0, r0, c8, c7, #0    @ Invalidate TLB  
        mrc     p15, #0, r0, c1, c0, #0    
        bic     r0, r0, #1      
        mcr     p15, #0, r0, c1, c0, #0    @ Clear MMU bit
        dsb  
        bx      lr

@*****************************************************************************
@ This API Enables MMU. 
@*****************************************************************************
CP15MMUEnable:
        mrc     p15, #0, r0, c1, c0, #0
        orr     r0, r0, #0x001
        mcr     p15, #0, r0, c1, c0, #0    @ Set MMU Enable bit
        dsb
        bx      lr

@*****************************************************************************
@ This API sets the interrupt vector table base address 
@ r0 - Interrput Vector Base Address
@*****************************************************************************
CP15VectorBaseAddrSet:
        mcr     p15, #0, r0, c12, c0, #0
        dsb
        bx      lr

@*****************************************************************************
@ This API invalidates the branch predictor 
@*****************************************************************************
CP15BranchPredictorInvalidate:
        mcr     p15, #0, r0, c7, c5, #6
        isb
        bx      lr

@*****************************************************************************
@ This API enables the branch predictor 
@*****************************************************************************
CP15BranchPredictionEnable:
        mrc     p15, #0, r0, c1, c0, #0
        orr     r0, r0, #0x00000800
        mcr     p15, #0, r0, c1, c0, #0
        bx      lr

@*****************************************************************************
@ This API disables the branch predictor 
@*****************************************************************************
CP15BranchPredictionDisable:
        mrc     p15, #0, r0, c1, c0, #0
        bic     r0, r0, #0x00000800
        mcr     p15, #0, r0, c1, c0, #0
        bx      lr

@*****************************************************************************
@ This API sets the domain access to 'client' 
@*****************************************************************************
CP15DomainAccessClientSet:
        ldr     r0, _CLIENTD 
        mcr     p15, #0, r0, c3, c0, #0
        dsb
        bx      lr


@*****************************************************************************
@ This API Disables specified features in CP15 control register
@  r0 -  features   Features to disable in Coprocessor 15 control
@                       register. 
@               'features' can take any OR a combination of the
@               below  values. 
@                CP15_CONTROL_TEXREMAP - TEX remap flag 
@                CP15_CONTROL_ACCESSFLAG - Access flag Control 
@                CP15_CONTROL_ALIGN_CHCK - Alignment Fault Checking 
@                CP15_CONTROL_MMU - To enable MMU 
@ 
@ Note: Other fields of the CP15 c1 control register are not given here
@       as they are not of importance for StarterWare. However, optionally
@       they can also be ADDed.
@
@*****************************************************************************
CP15ControlFeatureDisable:
        mrc     p15, #0, r1, c1, c0, #0 
        bic     r0, r1, r0  
        mcr     p15, #0, r0, c1, c0, #0
        dsb
        bx      lr

@*****************************************************************************
@ This API Enables specified features in CP15 control register
@  r0 -  features   Features to disable in Coprocessor 15 control
@                       register. 
@               'features' can take any OR a combination of the
@               below  values. 
@                CP15_CONTROL_TEXREMAP - TEX remap flag 
@                CP15_CONTROL_ACCESSFLAG - Access flag Control 
@                CP15_CONTROL_ALIGN_CHCK - Alignment Fault Checking 
@                CP15_CONTROL_MMU - To enable MMU 
@ 
@ Note: Other fields of the CP15 c1 control register are not given here
@       as they are not of importance for StarterWare. However, optionally
@       they can also be ADDed.
@
@*****************************************************************************
CP15ControlFeatureEnable:
        mrc     p15, #0, r1, c1, c0, #0 
        orr     r0, r1, r0  
        mcr     p15, #0, r0, c1, c0, #0
        dsb
        bx      lr

@*****************************************************************************
@ This API Configures the TTB control register to use only TTB0
@*****************************************************************************
CP15TtbCtlTtb0Config:
        mov     r0, #0x0
        mcr     p15, #0, r0, c2, c0, #2
        dsb
        bx      lr

@*****************************************************************************
@ This API Sets the specified fields in Auxiliary Control Register
@ r0 - Bit Mask for the bits to be set in Auxiliary Control Register
@*****************************************************************************
CP15AuxControlFeatureEnable:
        mrc     p15, #0, r1, c1, c0, #1 
        orr     r0,  r0, r1
        mcr     p15, #0, r0, c1, c0, #1
        dsb
        bx      lr

@*****************************************************************************
@ This API Clears the specified fields in Auxiliary Control Register
@ r0 - Bit Mask for the bits to be cleared in Auxiliary Control Register
@*****************************************************************************
CP15AuxControlFeatureDisable:
        mrc     p15, #0, r1, c1, c0, #1 
        bic     r0,  r1, r0
        mcr     p15, #0, r0, c1, c0, #1
        dsb
        bx      lr

@*****************************************************************************
@ This API returns the main ID register in r0
@*****************************************************************************
CP15MainIdPrimPartNumGet:
        mrc     p15, #0, r0, c0, c0, #0
        ubfx    r0, r0, #4, #12
        bx      lr

_CLIENTD: 
        .word  0x55555555
_FLD_MAX_WAY:
        .word  0x3ff
_FLD_MAX_IDX:
        .word  0x7ff

@
@ End of the file
@
        .end
