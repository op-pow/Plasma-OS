/* PlasmaOS kernel - link layout.
 * Built as a position-independent image (base 0): every reference is RIP
 * relative, so the loader can place it at any free physical address and pass
 * that address back through BOOT_INFO. */
ENTRY(_start)

SECTIONS
{
    . = 0;
    _kernel_start = .;

    .text : {
        *(.text*)
    }

    .rodata : {
        *(.rodata*)
    }

    .data : {
        *(.data*)
    }

    .bss : {
        *(COMMON)
        *(.bss*)
    }

    . = ALIGN(4096);
    _kernel_end = .;

    /DISCARD/ : {
        *(.comment*)
        *(.note*)
        *(.eh_frame*)
        *(.rela*)
        *(.dynamic*)
        *(.got*)
        *(.data.rel.ro*)
    }
}
