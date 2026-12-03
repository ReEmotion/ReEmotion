.set noreorder
.section .iopmod,"a",@progbits
.word _irx_id, _start, 0, _text_size, _data_size, _bss_size
.half 0x0100
.ascii "reemotion_psspcm\0"
.macro import name, ordinal
.global \name
\name:
    jr $31
    addiu $0,$0,\ordinal
.endm
.text
.word 0x41e00000,0,0x101
.ascii "sysclib\0"
import memset,14
.word 0,0
.word 0x41e00000,0,0x101
.ascii "thbase\0\0"
import CreateThread,4
import StartThread,6
import GetThreadId,20
.word 0,0
.word 0x41e00000,0,0x102
.ascii "thsemap\0"
import CreateSema,4
import iSignalSema,7
import WaitSema,8
.word 0,0
.word 0x41e00000,0,0x102
.ascii "intrman\0"
import CpuSuspendIntr,17
import CpuResumeIntr,18
.word 0,0
.word 0x41e00000,0,0x101
.ascii "sifcmd\0\0"
import sceSifInitRpc,14
import sceSifRegisterRpc,17
import sceSifSetRpcQueue,19
import sceSifRpcLoop,22
.word 0,0
# The actual installed freesd exports1.4. These are its unchanged public APIs;
# do not use the SDK header's higher default1.5 import requirement.
.word 0x41e00000,0,0x104
.ascii "libsd\0\0\0"
import sceSdInit,4
import sceSdSetParam,5
import sceSdBlockTrans,18
import sceSdBlockTransStatus,20
import sceSdSetTransCallback,21
.word 0,0
