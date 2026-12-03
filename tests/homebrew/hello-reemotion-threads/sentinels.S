.set noreorder
.set noat
.text
.balign 4
.globl thread_sentinels
.type thread_sentinels, @function
# a0=gate, a1=result. Keep guest and host nested call frames live over WaitSema.
thread_sentinels:
    addiu $sp, $sp, -80
    sq $s0, 0($sp)
    sq $s1, 16($sp)
    sd $ra, 32($sp)
    swc1 $f20, 40($sp)
    cfc1 $t0, $31
    sw $t0, 44($sp)
    or $s1, $a1, $zero
    lui $t0, %hi(thread_quad)
    addiu $t0, $t0, %lo(thread_quad)
    lq $s0, 0($t0)
    lui $t0, 0x1020
    ori $t0, $t0, 0x3040
    mthi $t0
    lui $t0, 0x5060
    ori $t0, $t0, 0x7080
    mtlo1 $t0
    lui $t0, 0x3fc0
    mtc1 $t0, $f20
    lui $t0, 0x0080
    ctc1 $t0, $31
    jal WaitSema
    nop
    sq $s0, 0($s1)
    mfhi $t0
    sw $t0, 16($s1)
    mflo1 $t0
    sw $t0, 20($s1)
    swc1 $f20, 24($s1)
    cfc1 $t0, $31
    lui $t1, 0x0080
    and $t0, $t0, $t1
    sw $t0, 28($s1)
    lwc1 $f20, 40($sp)
    lw $t0, 44($sp)
    ctc1 $t0, $31
    ld $ra, 32($sp)
    lq $s0, 0($sp)
    lq $s1, 16($sp)
    jr $ra
    addiu $sp, $sp, 80
.size thread_sentinels, . - thread_sentinels

.globl thread_clobber
.type thread_clobber, @function
thread_clobber:
    addiu $t0, $zero, 7
    mthi $t0
    mtlo1 $t0
    mtc1 $zero, $f20
    ctc1 $zero, $31
    jr $ra
    nop
.size thread_clobber, . - thread_clobber

.section .rodata.thread_quad, "a", @progbits
.balign 16
thread_quad:
.word 0x11223344, 0x55667788, 0x99aabbcc, 0xddeeff00
.section .note.GNU-stack, "", @progbits
