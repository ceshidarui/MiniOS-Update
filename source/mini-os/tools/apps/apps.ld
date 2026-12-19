/* Link script for MiniOS external applications written in C.
   The kernel jumps straight to APP_LOAD_ADDR, so _start must be the very
   first byte of the image: build with -ffunction-sections and keep the
   .text._start fragment at the front. */
ENTRY(_start)

SECTIONS
{
    . = 0x340000;

    .text : {
        KEEP(*(.text._start))
        *(.text*)
        *(.rodata*)
    }

    .data : {
        *(.data*)
    }

    .bss : {
        *(.bss*)
        *(COMMON)
    }

    /DISCARD/ : {
        *(.eh_frame*)
        *(.note*)
        *(.comment)
    }
}
