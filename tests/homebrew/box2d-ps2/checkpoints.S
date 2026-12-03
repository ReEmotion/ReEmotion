    .set noreorder
    .text
    .balign 4
    .globl box_ready
    .type box_ready, @function
box_ready:
    jr $ra
    nop
    .size box_ready, . - box_ready
    .globl box_complete
    .type box_complete, @function
box_complete:
    jr $ra
    nop
    .size box_complete, . - box_complete
    .globl box_done
    .type box_done, @function
box_done:
    jr $ra
    nop
    .size box_done, . - box_done
    .section .note.GNU-stack, "", @progbits
