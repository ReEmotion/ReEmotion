.set noreorder
.set noat
.set nomacro
.section .iopmod,"a",@progbits
.word 0,_start,0,0,0,0
.half 0x100
.ascii "reemotion_lifecycle\0"
.text
.global _start
_start:
    bltz $4,stop
    nop
    jr $31
    addiu $2,$0,2
stop:
    jr $31
    addiu $2,$0,1
