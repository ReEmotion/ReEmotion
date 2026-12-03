    .set noreorder
    .set noat
    .set nomacro
    .text
# Each probe saves its caller's link before the tested conditional link writes
# r31. The slot changes the predicate input as well as the counted effect.
    .macro PROBE name, link=0, cop=0
    .globl probe_\name
    .type probe_\name,@function
probe_\name:
    addiu $sp,$sp,-16
    sd $ra,0($sp)
    or $8,$a1,$zero
    or $10,$zero,$zero
    or $11,$zero,$zero
    .if \cop
    \name 1f
    .else
    \name $8,1f
    .endif
    addiu $8,$8,1
0:
    beq $zero,$zero,2f
    nop
1:
    addiu $11,$zero,1
2:
    .if \link
    lui $12,%hi(0b)
    addiu $12,$12,%lo(0b)
    xor $12,$ra,$12
    .else
    or $12,$zero,$zero
    .endif
    xor $10,$8,$a1
    sltu $10,$zero,$10
    sw $11,0($a0)
    sw $10,4($a0)
    sw $12,8($a0)
    ld $ra,0($sp)
    jr $ra
    addiu $sp,$sp,16
    .size probe_\name,.-probe_\name
    .endm
    PROBE BLTZAL,1
    PROBE BLTZL
    PROBE BGEZL
    PROBE BLTZALL,1
    PROBE BGEZALL,1
    PROBE BLEZL
    PROBE BGTZL
    PROBE BC0FL,0,1
    PROBE BC0TL,0,1
    .section .note.GNU-stack,"",@progbits
    .text
    .globl scalar_hex32
    .type scalar_hex32,@function
scalar_hex32:
    lw $8,0($a0)
    addiu $9,$zero,28
    lui $10,%hi(scalar_digits)
    addiu $10,$10,%lo(scalar_digits)
    lui $11,0x1001
3:
    srlv $12,$8,$9
    andi $12,$12,15
    addu $12,$10,$12
    lbu $12,0($12)
4:
    lw $13,-0xed0($11)
    andi $13,$13,0xf000
    ori $14,$zero,0x8000
    beq $13,$14,4b
    nop
    sb $12,-0xe80($11)
    addiu $9,$9,-4
    bgez $9,3b
    nop
    jr $ra
    nop
    .size scalar_hex32,.-scalar_hex32
    .section .rodata.scalar,"a",@progbits
scalar_digits: .ascii "0123456789abcdef"
