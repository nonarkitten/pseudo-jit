@ move_images.S -- the bootloader and the runtime that the Kickstart bundle carries for the move from 1.1 (move11.c). MOVE_BOOT and MOVE_RT are the paths of
@ miniboot.bin and runtime.slot (mk/board.mk).
@
@ Copyright (c) 2026 the Buffee Project - http://www.buffee.ca
@ Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
        .section .rodata.move, "a"
        .global move_boot, move_boot_end, move_rt, move_rt_end
        .balign 4
move_boot:
        .incbin MOVE_BOOT
move_boot_end:
        .balign 4
move_rt:
        .incbin MOVE_RT
move_rt_end:
