    .text
    .globl reemotion_invoke_serial_entry
    .hidden reemotion_invoke_serial_entry
    .type reemotion_invoke_serial_entry,@function
# (entry, machine, context, stack_top) -> u32
# SysV r12 is preserved by the generated entry and all providers.
reemotion_invoke_serial_entry:
    pushq %r12
    movq %rsp, %r12
    movq %rdi, %r11
    movq %rcx, %rsp
    andq $-16, %rsp
    movq %rsi, %rdi
    movq %rdx, %rsi
    call *%r11
    movq %r12, %rsp
    popq %r12
    ret
    .size reemotion_invoke_serial_entry,.-reemotion_invoke_serial_entry
    .section .note.GNU-stack,"",@progbits
