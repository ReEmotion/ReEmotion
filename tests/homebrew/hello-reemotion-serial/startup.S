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

    .section .note.GNU-stack, "", @progbits
