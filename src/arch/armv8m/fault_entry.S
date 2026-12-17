@ src/arch/armv8m/fault_entry.S
@ MemManage entry stub, installed in the vector table by vm_init().
@
@ Calls vm_fault_handler(hw, saved, exc_return, fpsave):
@   hw         hardware-stacked frame (MSP or PSP)
@   saved      r3-r11 and EXC_RETURN, pushed here
@   fpsave     NULL, unless the faulting instruction is a floating-point
@              load/store (VLDR/VSTR/VLDM/VSTM). Then the FP registers are
@              made reachable in memory, and restored from there on return:
@                - extended frame (EXC_RETURN bit 4 = 0): s0-s15 are in the
@                  hardware frame (the vpush below makes the core store them,
@                  as lazy stacking reserved the space only); fpsave = s16-s31
@                - basic frame (no FP context): fpsave = s0-s31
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
    ldr     r1, [r0, #24]          @ stacked PC
    ldrh    r1, [r1]               @ first halfword of the faulting instruction
    and     r1, r1, #0xFE00
    cmp     r1, #0xEC00            @ 1110 110x: coprocessor/FP load/store
    beq     fp_entry

    push    {r3-r11, lr}
    mov     r1, sp
    mov     r2, lr
    movs    r3, #0
    bl      vm_fault_handler
    pop     {r3-r11, lr}
    bx      lr

fp_entry:
    tst     lr, #0x10
    ite     eq
    vpusheq {s16-s31}
    vpushne {s0-s31}
    push    {r3-r11, lr}
    mov     r1, sp
    mov     r2, lr
    add     r3, sp, #40            @ just above the 10 words pushed
    bl      vm_fault_handler
    pop     {r3-r11, lr}
    tst     lr, #0x10
    ite     eq
    vpopeq  {s16-s31}
    vpopne  {s0-s31}
    bx      lr
