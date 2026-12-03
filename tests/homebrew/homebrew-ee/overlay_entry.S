    .set noreorder
    .set noat
    .section .text.overlay_entry,"ax",@progbits
    .balign 4
    .globl serial_overlay_entry
    .type serial_overlay_entry,@function
serial_overlay_entry:
    lui $gp,%hi(_gp)
    addiu $gp,$gp,%lo(_gp)
    lui $sp,%hi(serial_stack_end)
    addiu $sp,$sp,%lo(serial_stack_end)
    jal overlay_suite
    nop
    or $a0,$v0,$zero
    addiu $v1,$zero,4
    syscall 0
1:
    beq $zero,$zero,1b
    nop
    .size serial_overlay_entry,.-serial_overlay_entry
    .section .note.GNU-stack,"",@progbits
