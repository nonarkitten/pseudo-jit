@ byteorder.inc -- for assembly what platform/byteorder.h is for C: the instructions that one byte order needs and the other does not.
@
@ Guest code runs E=BE. In a little-endian build (the C little-endian) the routines that run C, or read what C wrote, switch to E=LE and back
@ (SETEND_LE / SETEND_BE), and a value stored big-endian is reversed where code running E=LE reads or writes it, as is a value C stored that code
@ running E=BE reads (REV_LE, REV16_LE). In a big-endian build (PJIT_BE: the C big-endian, linked BE8) everything runs E=BE and none of them exists.
@ Code is little-endian in memory in either build: an instruction that code running E=BE loads or stores as data is reversed in both (a plain `rev`);
@ one that code running E=LE loads or stores, and a little-endian device register, only in a big-endian build (REV_BE), as is a halfword of the Amiga's
@ bus on a board without the byte swapper, whose lanes are straight (REV16_BE). A guest halfword compared after a load in E=LE is spelled with G16 (MOVW_G16).
	.macro	SETEND_LE
	.ifndef	PJIT_BE
	setend	le
	.endif
	.endm
	.macro	SETEND_BE
	.ifndef	PJIT_BE
	setend	be
	.endif
	.endm
	.macro	REV_LE rd, rs, cc=
	.ifdef	PJIT_BE
	.ifnc	\rd, \rs
	mov\cc	\rd, \rs
	.endif
	.else
	rev\cc	\rd, \rs
	.endif
	.endm
	.macro	REV16_LE rd, rs
	.ifdef	PJIT_BE
	.ifnc	\rd, \rs
	mov	\rd, \rs
	.endif
	.else
	rev16	\rd, \rs
	.endif
	.endm
	.macro	REV_BE rd, rs
	.ifdef	PJIT_BE
	rev	\rd, \rs
	.else
	.ifnc	\rd, \rs
	mov	\rd, \rs
	.endif
	.endif
	.endm
	.macro	REV16_BE rd, rs
	.ifdef	PJIT_BE
	rev16	\rd, \rs
	.else
	.ifnc	\rd, \rs
	mov	\rd, \rs
	.endif
	.endif
	.endm
@ movw rd, #v where v is a guest halfword as a load in the C's byte order reads it (v is written as the guest sees it)
	.macro	MOVW_G16 rd, v
	.ifdef	PJIT_BE
	movw	\rd, #(\v)
	.else
	movw	\rd, #((((\v) >> 8) & 0xFF) | (((\v) & 0xFF) << 8))
	.endif
	.endm
@ mov rd, #v where v is a 32-bit value stored big-endian, as a load in the C's byte order reads it
	.macro	MOV_BE32 rd, v
	.ifdef	PJIT_BE
	mov	\rd, #(\v)
	.else
	mov	\rd, #((((\v) >> 24) & 0xFF) | (((\v) >> 8) & 0xFF00) | (((\v) & 0xFF00) << 8) | (((\v) & 0xFF) << 24))
	.endif
	.endm
