    .set noreorder
    .set noat
    .section .text,"ax",@progbits
    .globl tlb_initialize
    .type tlb_initialize,@function
tlb_initialize:
    lui $8,%hi(tlb_table)
    addiu $8,$8,%lo(tlb_table)
    addiu $9,$zero,4
1:
    lw $10,0($8)
    mtc0 $10,$0
    lw $10,4($8)
    mtc0 $10,$5
    lw $10,8($8)
    mtc0 $10,$10
    lw $10,12($8)
    mtc0 $10,$2
    lw $10,16($8)
    mtc0 $10,$3
    tlbwi
    sync.p
    addiu $8,$8,20
    addiu $9,$9,-1
    bne $9,$zero,1b
    nop
    jr $ra
    nop
    .size tlb_initialize,.-tlb_initialize
    .section .rodata,"a",@progbits
    .balign 4
tlb_table:
    .word 40,0,0x40000000,0x0000601f,0x0000605f
    .word 41,0,0x40002000,0x0000609f,0x000060df
    .word 42,0,0x50000000,0x8000001f,0x0000001f
    .word 43,0,0x60000000,0x004003d7,0x00000011
    .section .note.GNU-stack,"",@progbits
