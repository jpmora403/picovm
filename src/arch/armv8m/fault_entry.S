@ src/arch/armv8m/fault_entry.S
    .syntax unified
    .thumb
    .text

    .global isr_memmanage
    .type   isr_memmanage, %function
    .thumb_func
isr_memmanage:
    tst     lr, #4
    ite     eq
    mrseq   r0, msp
    mrsne   r0, psp
    push    {r3-r11, lr}
    mov     r1, sp
    mov     r2, lr
    bl      vm_fault_handler
    pop     {r3-r11, lr}
    bx      lr
