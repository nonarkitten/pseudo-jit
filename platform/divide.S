@ divide.S -- the integer division GCC calls on a CPU without a divide instruction (the Cortex-A8): the run-time ABI's __aeabi_uidiv, __aeabi_idiv
@ and their *mod forms, and the 64-bit __aeabi_uldivmod and __aeabi_ldivmod. Every image links these in place of libgcc's, in either byte order.
@
@ Shift and subtract, one quotient bit per step: the 32-bit forms first line the divisor up under the dividend's top bit (CLZ), so they take as many steps
@ as the quotient has bits; the 64-bit forms take 64. Nothing in the translator divides: these serve printing and reports. The quotient rounds towards
@ zero and the remainder has the dividend's sign, as C's / and %. A zero divisor gives a meaningless quotient and no trap.
@
@ A 64-bit value is a register pair whose order is the byte order's (AAPCS): r0 holds the low word little-endian, the high word big-endian.

        .syntax unified
        .arm
        .text

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define LO(a, b) b
#define HI(a, b) a
#else
#define LO(a, b) a
#define HI(a, b) b
#endif

@ q := n / d, n := n % d (unsigned, 32 bits); t is clobbered, n and q are distinct from d and t
        .macro  UDIV32 q, n, d, t
        clz     \t, \d
        clz     \q, \n
        subs    \t, \t, \q                      @ how far the divisor moves up to line up with the dividend
        mov     \q, #0
        blo     2f                              @ the divisor is longer: the quotient is 0
        mov     \d, \d, lsl \t
1:      cmp     \n, \d
        subhs   \n, \n, \d
        adc     \q, \q, \q                      @ the next quotient bit: whether it went
        mov     \d, \d, lsr #1
        subs    \t, \t, #1
        bpl     1b
2:
        .endm

        .global __aeabi_uidiv
        .global __aeabi_uidivmod
        .type   __aeabi_uidiv, %function
        .type   __aeabi_uidivmod, %function
__aeabi_uidiv:                                  @ r0 = r0 / r1
__aeabi_uidivmod:                               @ r0 = r0 / r1, r1 = r0 % r1
        UDIV32  r2, r0, r1, r3
        mov     r1, r0
        mov     r0, r2
        bx      lr

        .global __aeabi_idiv
        .global __aeabi_idivmod
        .type   __aeabi_idiv, %function
        .type   __aeabi_idivmod, %function
__aeabi_idiv:
__aeabi_idivmod:
        and     r12, r0, #0x80000000            @ bit 31: the remainder's sign (the dividend's)
        eor     r2, r0, r1
        orr     r12, r12, r2, lsr #31           @ bit 0: the quotient's sign
        cmp     r0, #0
        rsblt   r0, r0, #0
        cmp     r1, #0
        rsblt   r1, r1, #0
        UDIV32  r2, r0, r1, r3
        mov     r1, r0
        mov     r0, r2
        tst     r12, #1
        rsbne   r0, r0, #0
        tst     r12, #0x80000000
        rsbne   r1, r1, #0
        bx      lr

@ The 64-bit core: n (r0 / r1) / d (r2 / r3) -> the quotient in n's registers, the remainder in d's. The dividend shifts up through the remainder (r4 / r5,
@ with a 65th bit in r12), the quotient's bits shifting in behind it. r6-r8 are clobbered (saved by the caller).
        .macro  UDIV64
        mov     r4, #0
        mov     r5, #0
        mov     r6, #64
1:      adds    LO(r0, r1), LO(r0, r1), LO(r0, r1)
        adcs    HI(r0, r1), HI(r0, r1), HI(r0, r1)
        adcs    r4, r4, r4
        adcs    r5, r5, r5
        mov     r12, #0
        adc     r12, r12, #0
        subs    r7, r4, LO(r2, r3)
        sbcs    r8, r5, HI(r2, r3)
        sbcs    r12, r12, #0                    @ carry set: the remainder reached the divisor
        movhs   r4, r7
        movhs   r5, r8
        orrhs   LO(r0, r1), LO(r0, r1), #1
        subs    r6, r6, #1
        bne     1b
        mov     LO(r2, r3), r4
        mov     HI(r2, r3), r5
        .endm

        .global __aeabi_uldivmod
        .type   __aeabi_uldivmod, %function
__aeabi_uldivmod:                               @ r0:r1 = n / d, r2:r3 = n % d
        push    {r4-r8, lr}
        UDIV64
        pop     {r4-r8, pc}

        .global __aeabi_ldivmod
        .type   __aeabi_ldivmod, %function
__aeabi_ldivmod:
        push    {r4-r9, lr}
        and     r9, HI(r0, r1), #0x80000000     @ bit 31: the remainder's sign
        eor     r4, HI(r0, r1), HI(r2, r3)
        orr     r9, r9, r4, lsr #31             @ bit 0: the quotient's sign
        tst     HI(r0, r1), #0x80000000
        beq     1f
        rsbs    LO(r0, r1), LO(r0, r1), #0
        rsc     HI(r0, r1), HI(r0, r1), #0
1:      tst     HI(r2, r3), #0x80000000
        beq     2f
        rsbs    LO(r2, r3), LO(r2, r3), #0
        rsc     HI(r2, r3), HI(r2, r3), #0
2:      UDIV64
        tst     r9, #1
        beq     3f
        rsbs    LO(r0, r1), LO(r0, r1), #0
        rsc     HI(r0, r1), HI(r0, r1), #0
3:      tst     r9, #0x80000000
        beq     4f
        rsbs    LO(r2, r3), LO(r2, r3), #0
        rsc     HI(r2, r3), HI(r2, r3), #0
4:      pop     {r4-r9, pc}
