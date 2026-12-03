.set noreorder
.set noat
.text
.global kernel_cycle_call
.type kernel_cycle_call,@function
kernel_cycle_call:
    addiu $sp,$sp,-48
    sw $ra,44($sp)
    sw $s0,40($sp)
    sw $s1,36($sp)
    sw $s2,32($sp)
    sw $s3,28($sp)
    addu $s0,$a0,$zero
    lw $s1,0($s0)
    nop
    addu $a0,$s1,$zero
    jal GetTimerCounter
    nop
    addu $s2,$v0,$zero
    lw $t9,4($s0)
    lw $a0,8($s0)
    lw $a1,12($s0)
    lw $a2,16($s0)
    lw $a3,20($s0)
    jalr $t9
    nop
    addu $s3,$v0,$zero
    addu $a0,$s1,$zero
    jal GetTimerCounter
    nop
    subu $t0,$v0,$s2
    sw $s3,24($s0)
    sw $t0,28($s0)
    lw $ra,44($sp)
    lw $s0,40($sp)
    lw $s1,36($sp)
    lw $s2,32($sp)
    lw $s3,28($sp)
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
.global kernel_cycle_mult4,kernel_cycle_div4
kernel_cycle_mult4:
    .rept 4
    multu $a0,$a1
    mflo $v0
    .endr
    jr $ra
    nop
kernel_cycle_div4:
    .rept 4
    .word 0x0085001b # divu a0,a1 without assembler zero-divisor expansion
    mflo $v0
    .endr
    jr $ra
    nop
