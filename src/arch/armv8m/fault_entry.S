@ src/arch/armv8m/fault_entry.S
@ MemManage entry stub, installed in the vector table by vm_init().
    .syntax unified
    .thumb
    .text

    .global vm_fault_entry
    .type   vm_fault_entry, %function
    .thumb_func
vm_fault_entry:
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
