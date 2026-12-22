ENTRY(_start)

SECTIONS
{
    . = 0x00200000;

    .text ALIGN(4096) : {
        __text_start = .;
        KEEP(*(.text.boot))
        *(.text .text.*)
        . = ALIGN(4096);
        __text_end = .;
    }

    .rodata ALIGN(4096) : {
        __rodata_start = .;
        *(.rodata .rodata.*)
        . = ALIGN(8);
        __init_array_start = .;
        KEEP(*(.init_array .init_array.*))
        __init_array_end = .;
        . = ALIGN(4096);
        __rodata_end = .;
    }

    .data ALIGN(4096) : {
        __data_start = .;
        *(.data .data.*)
        . = ALIGN(4096);
        __data_end = .;
    }

    .bss ALIGN(4096) : {
        __bss_start = .;
        __supervisor_start = .;
        *(.bss.stack)
        *(.bss.supervisor)
        . = ALIGN(4096);
        __supervisor_end = .;
        *(.bss .bss.*)
        *(COMMON)
        *(.noinit .noinit.*)
        . = ALIGN(4096);
        __unprivileged_floor = .;
        *(.shizuku_heap .shizuku_heap.*)
        . = ALIGN(4096);
        __bss_end = .;
    }

    /DISCARD/ : {
        *(.eh_frame*)
        *(.note*)
        *(.comment)
    }
}
