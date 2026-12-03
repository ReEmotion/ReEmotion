    .set noreorder
    .text
    .macro CALL name, selector
    .globl \name
    .type \name, @function
\name:
    addiu $v1, $zero, \selector
    syscall 0
    jr $ra
    nop
    .size \name, . - \name
    .endm
    CALL SetupHeap, 0x3d
    CALL EndOfHeap, 0x3e
    CALL FlushCache, 0x64
    CALL GetMemorySize, 0x7f
    CALL SetOsdConfigParam, 0x4a
    CALL GetOsdConfigParam, 0x4b
    CALL ExitThread, 0x23
    CALL AddIntcHandler2, 0x10
    CALL RemoveIntcHandler, 0x11
    CALL EnableIntc, 0x14
    CALL DisableIntc, 0x15
    CALL iEnableIntc, -0x1a
    CALL iDisableIntc, -0x1b
    CALL AddDmacHandler2, 0x12
    CALL RemoveDmacHandler, 0x13
    CALL EnableDmac, 0x16
    CALL DisableDmac, 0x17
    CALL iEnableDmac, -0x1c
    CALL iDisableDmac, -0x1d
    CALL SifSetReg, 0x79
    CALL SifGetReg, 0x7a
    CALL SifStopDma, 0x6b
    CALL SifSetDChain, 0x78
    CALL iSifSetDChain, -0x78
    CALL CreateSema, 0x40
    CALL DeleteSema, 0x41
    CALL PollSema, 0x45
    CALL CreateThread, 0x20
    CALL StartThread, 0x22
    CALL DeleteThread, 0x21
    CALL ChangeThreadPriority, 0x29
    CALL SetSyscall, 0x74
    CALL Copy, 0x5a
    CALL GetEntryAddress, 0x5b
    .globl CopyWords
    .type CopyWords, @function
CopyWords:
    blez $a2, 2f
    nop
1:
    lw $v0, 0($a1)
    addiu $a1, $a1, 4
    sw $v0, 0($a0)
    addiu $a2, $a2, -4
    bgtz $a2, 1b
    addiu $a0, $a0, 4
2:
    jr $ra
    or $v0, $zero, $zero
    .size CopyWords, . - CopyWords
    .globl Exit
    .type Exit, @function
Exit:
    addiu $v1, $zero, 4
    syscall 0
1:
    beq $zero, $zero, 1b
    nop
    .size Exit, . - Exit
    .globl EIntr
    .type EIntr, @function
EIntr:
    ei
    sync.p
    jr $ra
    nop
    .size EIntr, . - EIntr
    .globl StartupSetT2
    .type StartupSetT2, @function
StartupSetT2:
    mfc0 $v0, $12
    addiu $v1, $zero, -25
    and $v0, $v0, $v1
    mtc0 $v0, $12
    sync.p
    sw $a1, 0($a0)
    mfc0 $v0, $12
    nop
    ori $v0, $v0, 0x10
    mtc0 $v0, $12
    sync.p
    jr $ra
    nop
    .size StartupSetT2, . - StartupSetT2
    .section .note.GNU-stack, "", @progbits
