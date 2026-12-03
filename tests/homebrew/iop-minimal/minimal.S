.set noreorder
.set noat
.set nomacro
.section .iopmod,"a",@progbits
# The entry metadata relocation is resolved by the IRX generator at base zero.
.word 0, _start, 0, 32, 0, 0
.half 0x0100
.ascii "reemotion_minimal\0"
.text
.global _start
.type _start,@function
_start:
    addiu $8,$0,4
    addiu $2,$0,0
1:
    addu $2,$2,$8
    addiu $8,$8,-1
    bne $8,$0,1b
    sll $0,$0,0
    jr $31
    ori $3,$0,0x1234
.size _start,.-_start
