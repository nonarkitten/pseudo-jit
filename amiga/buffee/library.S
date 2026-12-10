/* library.S -- buffee.library: how an Amiga program reaches the board (platform/buffee/control.h). Its RomTag follows the resident command's in the board's own memory
 * (resident.S, at $F01000 and up), where exec's scan of $F00000-$F7FFFF finds it at every cold start and makes the library (RTF_COLDSTART, RTF_AUTOINIT): OpenLibrary
 * finds it only where PJIT runs, so a program may try it on any Amiga. Its functions call PJIT's native features (docs/design/NATFEATS.md); the library is PJIT's own,
 * so they are never run where the NatFeats instructions are illegal.
 *   -30  BuffeeControl(request: A0) -> D0: BUFFEE_CONTROL's sub-function 1, the request block's result
 * Functions are only ever added, at the next offset.
 *
 * Copyright (c) 2026 the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
        .set    LIB_FLAGS, 14                   | struct Library
        .set    LIB_OPENCNT, 32
        .set    LIB_CONTROL, 34                 | ours: BUFFEE_CONTROL's ID
        .set    LIB_SIZE, 38

        .text
        .globl  buffee_libname
libtag:
        .word   0x4AFC                          | rt_MatchWord
        .long   libtag                          | rt_MatchTag
        .long   lib_end                         | rt_EndSkip
        .byte   0x81                            | rt_Flags: RTF_AUTOINIT, RTF_COLDSTART
        .byte   1                               | rt_Version
        .byte   9                               | rt_Type: NT_LIBRARY
        .byte   0                               | rt_Pri
        .long   buffee_libname                  | rt_Name
        .long   idstring                        | rt_IdString
        .long   inittab                         | rt_Init: what MakeLibrary takes

inittab:
        .long   LIB_SIZE, functions, 0, init
functions:
        .long   open, close, expunge, null, control, -1

/* init(d0 = the library, a0 = its segment list, a6 = SysBase): its node and version, and BUFFEE_CONTROL's ID; 0 (no library) if this PJIT has no such feature */
init:
        move.l  %d0,%a1
        move.b  #9,8(%a1)                       | ln_Type: NT_LIBRARY
        lea     buffee_libname(%pc),%a0
        move.l  %a0,10(%a1)                     | ln_Name
        move.b  #6,LIB_FLAGS(%a1)               | LIBF_SUMUSED, LIBF_CHANGED
        move.l  #0x00010000,20(%a1)             | lib_Version 1, lib_Revision 0
        lea     idstring(%pc),%a0
        move.l  %a0,24(%a1)                     | lib_IdString
        pea     ctlname(%pc)
        clr.l   -(%sp)
        .word   0x7300                          | NF_ID
        addq.l  #8,%sp
        move.l  %d0,LIB_CONTROL(%a1)
        beq.s   1f
        move.l  %a1,%d0
1:      rts

open:                                           | (a6 = the library, d0 = the version asked for)
        addq.w  #1,LIB_OPENCNT(%a6)
        bclr    #3,LIB_FLAGS(%a6)               | LIBF_DELEXP
        move.l  %a6,%d0
        rts
close:
        subq.w  #1,LIB_OPENCNT(%a6)
        moveq   #0,%d0                          | (it stays: its code is the board's and its base is 38 bytes)
        rts
expunge:
null:
        moveq   #0,%d0
        rts

control:                                        | BuffeeControl(request: a0) -> d0
        move.l  %a0,-(%sp)
        move.l  LIB_CONTROL(%a6),-(%sp)
        addq.l  #1,(%sp)                        | sub-function 1
        clr.l   -(%sp)
        .word   0x7301                          | NF_CALL
        lea     12(%sp),%sp
        rts

buffee_libname: .asciz  "buffee.library"
idstring:       .asciz  "buffee.library 1.0 (the Buffee board's services)"
ctlname:        .asciz  "BUFFEE_CONTROL"
        .balign 4
lib_end:
