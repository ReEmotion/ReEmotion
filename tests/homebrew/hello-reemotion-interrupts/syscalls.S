    .set noreorder
    .set noat
    .text
    .macro SERVICE name, selector
    .globl \name
    .type \name, @function
\name:
    addiu $v1, $zero, \selector
    syscall 0
    jr $ra
    nop
    .size \name, . - \name
    .endm
    SERVICE add_intc, 0x10
    SERVICE add_dmac, 0x12
    SERVICE enable_intc, 0x14
    SERVICE enable_dmac, 0x16
    .globl slot_handler
    .type slot_handler, @function
slot_handler:
    or $v0, $zero, $zero
    jr $ra
    sw $a0, 0($a1)
    .size slot_handler, . - slot_handler
    .globl wait_callbacks
    .type wait_callbacks, @function
wait_callbacks:
    addiu $t0, $zero, 0x1234
    lui $t1, 0x5678
    ori $t1, $t1, 0x9abc
    .globl wait_callbacks_begin
wait_callbacks_begin:
    di
    ei
1:
    lw $t2, 0($a0)
    nop
    beq $t2, $zero, 1b
    nop
    lui $t2, 0x5678
    ori $t2, $t2, 0x9abc
    xor $t1, $t1, $t2
    addiu $t0, $t0, -0x1234
    or $v0, $t0, $t1
    jr $ra
    nop
    .globl wait_callbacks_end
wait_callbacks_end:
    .size wait_callbacks, . - wait_callbacks
    .section .note.GNU-stack, "", @progbits
