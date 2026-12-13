/* rt_stub.ld -- the stand-in runtime where the bootloader puts a runtime: 0x402F0400. All of it lies in the megabyte 0x402, the only one it maps at its
   physical address. */
ENTRY(_start)
MEMORY { RT (rwx) : ORIGIN = 0x402F0400, LENGTH = 0xFC00 }
SECTIONS
{
    .text : { KEEP(*(.text.start)) *(.text*) *(.rodata*) } > RT
    .data : { *(.data*) . = ALIGN(4); } > RT
    .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > RT
    .stacks (NOLOAD) : ALIGN(8) {
        . += 0x400; __irq_stack_top = .;
        . += 0x200; __exc_stack_top = .;
        . += 0x800; __svc_stack_top = .;
    } > RT
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.attributes) *(.comment) }
}
