.set noreorder
.set noat
.set nomacro
.section .iopmod,"a",@progbits
.word 0,_start,0,0,0,0
.half 0x101
.ascii "reemotion_library\0"
.text
.global _start
_start:
    addiu $29,$29,-24
    sw $31,20($29)
    lui $4,%hi(exports)
    addiu $4,$4,%lo(exports)
    jal RegisterLibraryEntries
    nop
    lw $31,20($29)
    nop
    jr $31
    addiu $29,$29,24
return_zero:
    jr $31
    addu $2,$0,$0
add:
    jr $31
    addu $2,$4,$5
.balign 4
exports:
.word 0x41c00000,0,0x101
.ascii "remmath\0"
.word _start,return_zero,return_zero,return_zero,add,0
.word 0x41e00000,0,0x101
.ascii "loadcore"
RegisterLibraryEntries:
.word 0x03e00008,0x24000006
.word 0,0
