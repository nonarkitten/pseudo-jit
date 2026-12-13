/* miniboot.ld -- the bootloader at the top of the on-chip RAM (docs/buffee/BOOT_STAGES.md): 16 KB from 0x4030C000, window offset 0x1C000 (window.h). Its
   code and constants come first, from the page boundary; its variables, the handoff and its stacks start on the next page, so a stage may map the code read-only.
   The ROM loads the image at 0x402F0400 and start.S copies it here. The code is position-independent: nothing in it depends on this address but the copy. */
ENTRY(_start)
MEMORY { TOP (rwx) : ORIGIN = 0x4030C000, LENGTH = 0x4000 }
SECTIONS
{
    .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) . = ALIGN(4); __image_end = .; } > TOP
    .data : { *(.data*) } > TOP
    .bss ALIGN(4096) (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(8); __bss_end = .; } > TOP
    .stacks (NOLOAD) : {
        . += 0x400; __irq_stack_top = .;
        . += 0x100; __exc_stack_top = .;
        . += 0x400; __svc_stack_top = .;   /* the deepest paths (-fstack-usage) take about 300 bytes */
    } > TOP
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.attributes) *(.comment) }
}
ASSERT(SIZEOF(.data) == 0, "the bootloader has no initialised data: the image is its code and constants")
ASSERT(_start == 0x4030C000, "start.S copies the bootloader to 0x4030C000")
