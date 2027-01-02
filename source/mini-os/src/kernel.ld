ENTRY(_start)

SECTIONS
{
    . = 0x02000000;

    .text : {
        *(.entry)
          *(.text*)
        /* The update stamp must be the first "MiniOS-ver:" string in the
           image: older updaters scan forward and take the first hit. */
        *(.rodata.stamp)
        *(.rodata*)
    }

    .data : {
        *(.data*)
    }

    .bss : {
        __bss_start = .;
        *( .bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    }

    /* Unwind tables are useless in a freestanding kernel and otherwise
       consume ~28 KiB of the limited RAM below the VGA hole. */
    /DISCARD/ : {
        *(.eh_frame*)
        *(.eh_frame*)
        *(.note*)
    }

    . = ALIGN(4096);
    _kernel_end = .;
}
