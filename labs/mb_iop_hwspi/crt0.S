    .section .vectors, "ax"
    .global _start
_start:
    addik   r1, r0, 0xFFF0
    bri     main
    nop
    nop
    nop
    nop
    nop
    nop
