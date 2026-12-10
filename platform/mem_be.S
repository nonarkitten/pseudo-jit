@ mem_be.S — one big-endian load or store from code that runs little-endian (SETEND BE, access,
@ SETEND LE). See mem_be.h for what these are for; a big-endian build has them inline there, and nothing here.

        .ifndef PJIT_BE

        .global read_BE_byte
        .global read_BE_word
        .global read_BE_long
        .global write_BE_byte
        .global write_BE_word
        .global write_BE_long
        .sect ".text"
        
read_BE_byte:
        setend  BE
        ldrb    r0, [r0]
        setend  LE
        mov     pc, lr

read_BE_word:
        setend  BE
        ldrh    r0, [r0]
        setend  LE
        mov     pc, lr

read_BE_long:
        setend  BE
        ldr     r0, [r0]
        setend  LE
        mov     pc, lr

write_BE_byte:
        setend  BE
        strb    r1, [r0]
        setend  LE
        mov     pc, lr

write_BE_word:
        setend  BE
        strh    r1, [r0]
        setend  LE
        mov     pc, lr

write_BE_long:
        setend  BE
        str     r1, [r0]
        setend  LE
        mov     pc, lr
        .endif
