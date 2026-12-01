MEMORY
{
    BRAM (rwx) : ORIGIN = 0x00000000, LENGTH = 64K
}

SECTIONS
{
    .text : {
        *(.vectors)
        *(.text*)
        *(.rodata*)
    } > BRAM

    .data : {
        *(.data*)
    } > BRAM

    .bss : {
        *(.bss*)
        *(COMMON)
    } > BRAM

    . = 0x00002000;
    _mailbox = .;
}
