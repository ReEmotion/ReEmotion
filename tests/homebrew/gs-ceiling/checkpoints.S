    .set noreorder
    .text
    .balign 4
    .globl gs_ready
    .type gs_ready, @function
gs_ready:
    jr $ra
    nop
    .size gs_ready, . - gs_ready
    .globl gs_complete
    .type gs_complete, @function
gs_complete:
    jr $ra
    nop
    .size gs_complete, . - gs_complete
    .section .note.GNU-stack, "", @progbits
