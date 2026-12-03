.set noreorder
.set noat
.text
.global kernel_cycle_call
.type kernel_cycle_call,@function
kernel_cycle_call:
    addiu $sp,$sp,-48
    sd $ra,40($sp)
    sd $s0,32($sp)
    sd $s1,24($sp)
    addu $s0,$a0,$zero
    lw $t9,4($s0)
    lw $a0,8($s0)
    lw $a1,12($s0)
    lw $a2,16($s0)
    lw $a3,20($s0)
    sync.p
    mfc0 $s1,$9
    sync.p
    jalr $t9
    nop
    sync.p
    mfc0 $t0,$9
    sync.p
    subu $t0,$t0,$s1
    sw $v0,24($s0)
    sw $t0,28($s0)
    ld $ra,40($sp)
    ld $s0,32($sp)
    ld $s1,24($sp)
    jr $ra
    addiu $sp,$sp,48
.size kernel_cycle_call,.-kernel_cycle_call
.macro simple name, nops
.global \name
.type \name,@function
\name:
    .rept \nops
    nop
    .endr
    jr $ra
    nop
.size \name,.-\name
.endm
simple kernel_cycle_empty,0
simple kernel_cycle_nop16,16
simple kernel_cycle_nop64,64
