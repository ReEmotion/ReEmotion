.set noreorder
.set noat
.set nomacro
.section .iopmod,"a",@progbits
.word 0,_start,0,0,0,0
.half 0x100
.ascii "reemotion_client\0"
.text
.global _start
_start:
    addiu $29,$29,-24
    sw $31,20($29)
    addiu $4,$0,7
    jal add
    addiu $5,$0,5
    lw $31,20($29)
    nop
    jr $31
    addiu $29,$29,24
.balign 4
.word 0x41e00000,0,0x101
.ascii "remmath\0"
add:
.word 0x03e00008,0x24000004
.word 0,0
