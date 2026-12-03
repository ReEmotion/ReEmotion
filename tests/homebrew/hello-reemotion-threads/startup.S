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
    # Associate this existing execution stream with an EE root thread.
    or      $a0, $gp, $zero
    lui     $a1, %hi(serial_stack)
    addiu   $a1, $a1, %lo(serial_stack)
    addiu   $a2, $zero, 16384
    lui     $a3, %hi(thread_args)
    addiu   $a3, $a3, %lo(thread_args)
    lui     $8, %hi(thread_return)
    addiu   $8, $8, %lo(thread_return)
    addiu   $v1, $zero, 0x3c
    syscall 0
    or      $sp, $v0, $zero
    # Preserve CU bindings while enabling ordinary thread dispatch.
    mfc0    $8, $12
    lui     $9, 0x0001
    or      $8, $8, $9
    ori     $8, $8, 1
    mtc0    $8, $12
    sync.p
    jal     serial_main
    nop

    # The reference harness can inspect return value and restored SP here.
    .globl threads_returned
threads_returned:
    # Restore the harness completion stack after the kernel bootstrap reserve.
    lui     $sp, %hi(serial_stack_end)
    addiu   $sp, $sp, %lo(serial_stack_end)
    beq     $zero, $zero, serial_done
    nop
    .globl serial_done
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

    .section .bss.thread_args, "aw", @nobits
    .balign 16
thread_args:
    .space 16
