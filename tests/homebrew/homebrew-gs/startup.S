    .set noreorder
    .set noat

    .section .text.startup, "ax", @progbits
    .balign 4
    .globl __start
    .type __start, @function
__start:
    lui     $gp, %hi(_gp)
    addiu   $gp, $gp, %lo(_gp)
    lui     $sp, %hi(serial_stack_end)
    addiu   $sp, $sp, %lo(serial_stack_end)
#ifdef REEMOTION_GS_CASE_GROUPS
    # Install the caller's explicit arguments through the real guest syscall.
    # SetupThread(gp, static_stack, 16384, sargs, root_epilog).
    or      $a0, $gp, $zero
    lui     $a1, %hi(serial_stack)
    addiu   $a1, $a1, %lo(serial_stack)
    addiu   $a2, $zero, 16384
    lui     $a3, %hi(serial_arguments)
    addiu   $a3, $a3, %lo(serial_arguments)
    lui     $8, %hi(serial_done)
    addiu   $8, $8, %lo(serial_done)
    addiu   $v1, $zero, 0x3c
    syscall 0
    or      $sp, $v0, $zero
    lui     $a1, %hi(serial_arguments)
    addiu   $a1, $a1, %lo(serial_arguments)
    lw      $a0, 0($a1)
    addiu   $a1, $a1, 4
#endif
    jal     serial_main
    nop

    # The reference harness can inspect return value and restored SP here.
    .globl serial_done
    .type serial_done, @function
serial_done:
    # PS2SDK KExit ABI: a0 = exit code, v1 = kernel syscall number 4.
    or      $a0, $v0, $zero
    addiu   $v1, $zero, 4
    .globl serial_exit
serial_exit:
    syscall 0

    # KExit must not return. Retain a safe diagnostic stop if it does.
serial_exit_returned:
    beq     $zero, $zero, serial_exit_returned
    nop
    .size serial_done, . - serial_done
    .size __start, . - __start

    .section .bss.serial_stack, "aw", @nobits
    .balign 16
serial_stack:
    .space 16384
    .globl serial_stack_end
serial_stack_end:
#ifdef REEMOTION_GS_CASE_GROUPS
    # Guest32 sargs: argc + sixteen pointers + 256 string bytes.
    .balign 16
serial_arguments:
    .space 324
#endif

    .section .note.GNU-stack, "", @progbits

    .text
    .balign 4
    .globl gs_case_complete
    .type gs_case_complete, @function
gs_case_complete:
    jr $ra
    nop
    .size gs_case_complete, . - gs_case_complete
