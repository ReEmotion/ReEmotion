    .text
    .globl reemotion_ee_fiber_switch
    .hidden reemotion_ee_fiber_switch
    .type reemotion_ee_fiber_switch,@function
# Ordinary SysV call: caller-clobbered values have already been spilled.
reemotion_ee_fiber_switch:
    leaq 8(%rsp), %rax
    movq %rax, 0(%rdi)
    movq (%rsp), %rax
    movq %rax, 8(%rdi)
    movq %rbx, 16(%rdi)
    movq %rbp, 24(%rdi)
    movq %r12, 32(%rdi)
    movq %r13, 40(%rdi)
    movq %r14, 48(%rdi)
    movq %r15, 56(%rdi)
    stmxcsr 64(%rdi)
    fnstcw 68(%rdi)
    movq 0(%rsi), %rsp
    movq 16(%rsi), %rbx
    movq 24(%rsi), %rbp
    movq 32(%rsi), %r12
    movq 40(%rsi), %r13
    movq 48(%rsi), %r14
    movq 56(%rsi), %r15
    ldmxcsr 64(%rsi)
    fldcw 68(%rsi)
    jmp *8(%rsi)
    .size reemotion_ee_fiber_switch,.-reemotion_ee_fiber_switch
    .globl reemotion_ee_fiber_bootstrap
    .hidden reemotion_ee_fiber_bootstrap
    .type reemotion_ee_fiber_bootstrap,@function
reemotion_ee_fiber_bootstrap:
    movq %r12, %rdi
    call *%r13
    ud2
    .size reemotion_ee_fiber_bootstrap,.-reemotion_ee_fiber_bootstrap
    .section .note.GNU-stack,"",@progbits
