    .set noreorder
    .set noat
    .text
    .macro SERVICE name, selector
    .globl \name
    .type \name, @function
\name:
    addiu $v1, $zero, \selector
    syscall 0
    jr $ra
    nop
    .size \name, . - \name
    .endm
    SERVICE sif_set_dma, 0x77
    SERVICE sif_dma_stat, 0x76
    SERVICE isif_set_dma, -0x77
    SERVICE isif_dma_stat, -0x76
    .section .note.GNU-stack, "", @progbits
