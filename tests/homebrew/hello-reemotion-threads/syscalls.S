.set noreorder
.set noat
.text
.balign 4
.globl CreateThread
.type CreateThread, @function
CreateThread:
    addiu $v1, $zero, 32
    syscall 0
    jr $ra
    nop
.size CreateThread, . - CreateThread
.balign 4
.globl DeleteThread
.type DeleteThread, @function
DeleteThread:
    addiu $v1, $zero, 33
    syscall 0
    jr $ra
    nop
.size DeleteThread, . - DeleteThread
.balign 4
.globl StartThread
.type StartThread, @function
StartThread:
    addiu $v1, $zero, 34
    syscall 0
    jr $ra
    nop
.size StartThread, . - StartThread
.balign 4
.globl ExitThread
.type ExitThread, @function
ExitThread:
    addiu $v1, $zero, 35
    syscall 0
    jr $ra
    nop
.size ExitThread, . - ExitThread
.balign 4
.globl ExitDeleteThread
.type ExitDeleteThread, @function
ExitDeleteThread:
    addiu $v1, $zero, 0x24
    syscall 0
    jr $ra
    nop
.size ExitDeleteThread, . - ExitDeleteThread
.balign 4
.globl TerminateThread
.type TerminateThread, @function
TerminateThread:
    addiu $v1, $zero, 0x25
    syscall 0
    jr $ra
    nop
.size TerminateThread, . - TerminateThread
.balign 4
.globl ReleaseWaitThread
.type ReleaseWaitThread, @function
ReleaseWaitThread:
    addiu $v1, $zero, 0x2d
    syscall 0
    jr $ra
    nop
.size ReleaseWaitThread, . - ReleaseWaitThread
.balign 4
.globl iReleaseWaitThread
.type iReleaseWaitThread, @function
iReleaseWaitThread:
    addiu $v1, $zero, -0x2e
    syscall 0
    jr $ra
    nop
.size iReleaseWaitThread, . - iReleaseWaitThread
.balign 4
.globl SuspendThread
.type SuspendThread, @function
SuspendThread:
    addiu $v1, $zero, 0x37
    syscall 0
    jr $ra
    nop
.size SuspendThread, . - SuspendThread
.balign 4
.globl _iSuspendThread
.type _iSuspendThread, @function
_iSuspendThread:
    addiu $v1, $zero, -0x38
    syscall 0
    jr $ra
    nop
.size _iSuspendThread, . - _iSuspendThread
.balign 4
.globl ResumeThread
.type ResumeThread, @function
ResumeThread:
    addiu $v1, $zero, 0x39
    syscall 0
    jr $ra
    nop
.size ResumeThread, . - ResumeThread
.balign 4
.globl iResumeThread
.type iResumeThread, @function
iResumeThread:
    addiu $v1, $zero, -0x3a
    syscall 0
    jr $ra
    nop
.size iResumeThread, . - iResumeThread
.balign 4
.globl ChangeThreadPriority
.type ChangeThreadPriority, @function
ChangeThreadPriority:
    addiu $v1, $zero, 41
    syscall 0
    jr $ra
    nop
.size ChangeThreadPriority, . - ChangeThreadPriority
.balign 4
.globl iChangeThreadPriority
.type iChangeThreadPriority, @function
iChangeThreadPriority:
    addiu $v1, $zero, -0x2a
    syscall 0
    jr $ra
    nop
.size iChangeThreadPriority, . - iChangeThreadPriority
.balign 4
.globl RotateThreadReadyQueue
.type RotateThreadReadyQueue, @function
RotateThreadReadyQueue:
    addiu $v1, $zero, 43
    syscall 0
    jr $ra
    nop
.size RotateThreadReadyQueue, . - RotateThreadReadyQueue
.balign 4
.globl GetThreadId
.type GetThreadId, @function
GetThreadId:
    addiu $v1, $zero, 47
    syscall 0
    jr $ra
    nop
.size GetThreadId, . - GetThreadId
.balign 4
.globl SleepThread
.type SleepThread, @function
SleepThread:
    addiu $v1, $zero, 50
    syscall 0
    jr $ra
    nop
.size SleepThread, . - SleepThread
.balign 4
.globl WakeupThread
.type WakeupThread, @function
WakeupThread:
    addiu $v1, $zero, 51
    syscall 0
    jr $ra
    nop
.size WakeupThread, . - WakeupThread
.balign 4
.globl CancelWakeupThread
.type CancelWakeupThread, @function
CancelWakeupThread:
    addiu $v1, $zero, 53
    syscall 0
    jr $ra
    nop
.size CancelWakeupThread, . - CancelWakeupThread
.balign 4
.globl CreateSema
.type CreateSema, @function
CreateSema:
    addiu $v1, $zero, 64
    syscall 0
    jr $ra
    nop
.size CreateSema, . - CreateSema
.balign 4
.globl DeleteSema
.type DeleteSema, @function
DeleteSema:
    addiu $v1, $zero, 65
    syscall 0
    jr $ra
    nop
.size DeleteSema, . - DeleteSema
.balign 4
.globl SignalSema
.type SignalSema, @function
SignalSema:
    addiu $v1, $zero, 66
    syscall 0
    jr $ra
    nop
.size SignalSema, . - SignalSema
.balign 4
.globl WaitSema
.type WaitSema, @function
WaitSema:
    addiu $v1, $zero, 68
    syscall 0
    jr $ra
    nop
.size WaitSema, . - WaitSema
.balign 4
.globl PollSema
.type PollSema, @function
PollSema:
    addiu $v1, $zero, 69
    syscall 0
    jr $ra
    nop
.size PollSema, . - PollSema
.balign 4
.globl ReferThreadStatus
.type ReferThreadStatus, @function
ReferThreadStatus:
    addiu $v1, $zero, 0x30
    syscall 0
    jr $ra
    nop
.size ReferThreadStatus, . - ReferThreadStatus
.balign 4
.globl iReferThreadStatus
.type iReferThreadStatus, @function
iReferThreadStatus:
    addiu $v1, $zero, -0x31
    syscall 0
    jr $ra
    nop
.size iReferThreadStatus, . - iReferThreadStatus
.balign 4
.globl ReferSemaStatus
.type ReferSemaStatus, @function
ReferSemaStatus:
    addiu $v1, $zero, 0x47
    syscall 0
    jr $ra
    nop
.size ReferSemaStatus, . - ReferSemaStatus
.balign 4
.globl iReferSemaStatus
.type iReferSemaStatus, @function
iReferSemaStatus:
    addiu $v1, $zero, -0x48
    syscall 0
    jr $ra
    nop
.size iReferSemaStatus, . - iReferSemaStatus
.globl thread_return
.type thread_return, @function
thread_return:
    addiu $v1, $zero, 0x23
    syscall 0
    break 0
.size thread_return, . - thread_return
.section .note.GNU-stack,"",@progbits
