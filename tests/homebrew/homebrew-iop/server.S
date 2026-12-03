.set noreorder
.set noat
.set nomacro
.section .iopmod,"a",@progbits
.ifdef REEMOTION_KERNEL_CYCLES
.word 0, _start, 0, _text_size, _data_size, _bss_size
.else
.word 0, _start, 0, 0, 0, 0
.endif
.half 0x0100
.ascii "reemotion_rpc\0"
.text
.global _start
.type _start,@function
_start:
    addiu $29,$29,-32
    sw $31,28($29)
    lui $4,%hi(sema_descriptor)
    jal CreateSema
    addiu $4,$4,%lo(sema_descriptor)
    lui $8,%hi(sema_id)
    sw $2,%lo(sema_id)($8)
    lui $4,%hi(helper_descriptor)
    jal CreateThread
    addiu $4,$4,%lo(helper_descriptor)
    lui $8,%hi(helper_id)
    sw $2,%lo(helper_id)($8)
    lui $4,%hi(thread_descriptor)
    addiu $4,$4,%lo(thread_descriptor)
    jal CreateThread
    nop
    addu $4,$2,$0
    jal StartThread
    addu $5,$0,$0
    lw $31,28($29)
    addu $2,$0,$0
    jr $31
    addiu $29,$29,32
.size _start,.-_start
.type cycle_probe,@function
cycle_probe:
    # Uncalled arithmetic entry for native/interpreter cycle-credit tests.
    .word 0x01090018 # mult t0,t1
    .word 0x01090019 # multu t0,t1
    .word 0x0109001a # div t0,t1
    .word 0x0109001b # divu t0,t1
    jr $31
    nop
.size cycle_probe,.-cycle_probe
.type worker,@function
worker:
    addiu $29,$29,-48
    sw $31,44($29)
    jal GetThreadId
    nop
    lui $4,%hi(queue)
    addiu $4,$4,%lo(queue)
    addu $5,$2,$0
    jal SetRpcQueue
    nop
    lui $4,%hi(server)
    addiu $4,$4,%lo(server)
    lui $5,0x5245
    ori $5,$5,0x4d4f
    lui $6,%hi(callback)
    addiu $6,$6,%lo(callback)
    lui $7,%hi(buffer)
    addiu $7,$7,%lo(buffer)
    sw $0,16($29)
    sw $0,20($29)
    lui $8,%hi(queue)
    addiu $8,$8,%lo(queue)
    sw $8,24($29)
    jal RegisterRpc
    nop
    lui $4,%hi(queue)
    addiu $4,$4,%lo(queue)
    jal RpcLoop
    nop
    lw $31,44($29)
    nop
    jr $31
    addiu $29,$29,48
.size worker,.-worker
.type callback,@function
callback:
.ifdef REEMOTION_KERNEL_CYCLES
    addiu $8,$0,90
    bne $4,$8,callback_normal
    nop
    j kernel_cycle_probe_iop
    nop
callback_normal:
.endif
    addiu $8,$0,9
    bne $4,$8,callback_result
    nop
    addiu $29,$29,-32
    sw $31,28($29)
    sw $4,20($29)
    sw $5,16($29)
    lui $8,%hi(helper_id)
    lw $4,%lo(helper_id)($8)
    lui $8,%hi(sema_id)
    lw $5,%lo(sema_id)($8)
    jal StartThread
    nop
    lui $8,%hi(sema_id)
    lw $4,%lo(sema_id)($8)
    jal WaitSema
    nop
    lw $31,28($29)
    lw $4,20($29)
    lw $5,16($29)
    addiu $29,$29,32
callback_result:
    lw $8,0($5)
    nop
    addu $8,$8,$4
    sw $8,0($5)
    jr $31
    addu $2,$5,$0
.size callback,.-callback
.type helper,@function
helper:
    jal SignalSema
    nop
    jal ExitThread
    nop
.size helper,.-helper
.balign 4
.word 0x41e00000,0,0x101
.ascii "thbase\0\0"
CreateThread:
.word 0x03e00008,0x24000004
StartThread:
.word 0x03e00008,0x24000006
GetThreadId:
.ifdef REEMOTION_KERNEL_CYCLES
.global GetThreadId
.endif
.word 0x03e00008,0x24000014
ExitThread:
.word 0x03e00008,0x24000008
.word 0,0
.word 0x41e00000,0,0x101
.ascii "thsemap\0"
CreateSema:
.ifdef REEMOTION_KERNEL_CYCLES
.global CreateSema
.endif
.word 0x03e00008,0x24000004
SignalSema:
.ifdef REEMOTION_KERNEL_CYCLES
.global SignalSema
.endif
.word 0x03e00008,0x24000006
WaitSema:
.ifdef REEMOTION_KERNEL_CYCLES
.global WaitSema
.endif
.word 0x03e00008,0x24000008
.ifdef REEMOTION_KERNEL_CYCLES
.global DeleteSema,PollSema
DeleteSema: .word 0x03e00008,0x24000005
PollSema: .word 0x03e00008,0x24000009
.endif
.word 0,0
.word 0x41e00000,0,0x101
.ascii "sifcmd\0\0"
SetRpcQueue:
.word 0x03e00008,0x24000013
RegisterRpc:
.word 0x03e00008,0x24000011
RpcLoop:
.word 0x03e00008,0x24000016
.word 0,0
.ifdef REEMOTION_KERNEL_CYCLES
.macro probe_import name, ordinal
.global \name
\name: .word 0x03e00008,0x24000000+\ordinal
.endm
.word 0x41e00000,0,0x101
.ascii "timrman\0"
probe_import AllocHardTimer,4
probe_import FreeHardTimer,6
probe_import SetTimerMode,7
probe_import SetTimerCounter,9
probe_import GetTimerCounter,10
.word 0,0
.word 0x41e00000,0,0x102
.ascii "intrman\0"
probe_import CpuSuspendIntr,17
probe_import CpuResumeIntr,18
.word 0,0
.word 0x41e00000,0,0x101
.ascii "sysclib\0"
probe_import memcpy,12
probe_import memset,14
.word 0,0
.endif
.data
.balign 4
thread_descriptor:
.word 0x02000000,0,worker,8192,32
helper_descriptor:
.word 0x02000000,0,helper,8192,64
sema_descriptor:
.word 0,0,0,1
.bss
.balign 16
queue: .space 24
server: .space 80
buffer: .space 256
sema_id: .space 4
helper_id: .space 4
