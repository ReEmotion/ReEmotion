.set noreorder
.set noat
.set nomacro
.section .iopmod,"a",@progbits
.word 0,_start,0,0,0,0
.half 0x100
.ascii "reemotion_mmio\0"
.text
.global _start
_start:
    lui $8,0xbf80
    ori $8,$8,0x1800
    addiu $9,$0,0x1234
    sw $9,0($8)
    lw $2,0($8)
    nop
    sw $2,4($8)
    jr $31
    nop
