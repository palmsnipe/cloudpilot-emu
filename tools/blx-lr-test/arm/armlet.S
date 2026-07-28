    .syntax unified
    .arch armv5te
    .arm

    .section .text.armlet, "ax", %progbits
    .align 2
    .global BlxLrArmlet
    .type BlxLrArmlet, %function

BlxLrArmlet:
    mov     r3, lr
    mov     r0, #0
    adr     lr, ThumbTarget
    orr     lr, lr, #1
    blx     lr

ReturnToPalm:
    mov     lr, r3
    bx      lr

    .thumb
    .align 1
    .thumb_func
ThumbTarget:
    movs    r0, #1
    bx      lr

    .size BlxLrArmlet, . - BlxLrArmlet
