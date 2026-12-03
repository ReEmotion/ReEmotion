.set noreorder
.section .iopmod,"a",@progbits
.word 0,_start,0,0,0,0
.half 0x100
.ascii "reemotion_cdvd\0"
.text
.global _start
_start:
    addiu $29,$29,-32
    sw $31,28($29)
    jal CdInit
    addu $4,$0,$0
    addiu $8,$0,1
    bne $2,$8,failed
    nop
    lui $4,%hi(callback)
    jal CdCallback
    addiu $4,$4,%lo(callback)
    bne $2,$0,failed
    nop
    lui $4,%hi(info)
    addiu $4,$4,%lo(info)
    lui $5,%hi(path)
    jal CdSearchFile
    addiu $5,$5,%lo(path)
    addiu $8,$0,1
    bne $2,$8,failed
    nop
    lui $8,%hi(info)
    addiu $8,$8,%lo(info)
    lw $9,0($8)
    addiu $10,$0,24
    bne $9,$10,failed
    nop
    lw $9,4($8)
    addiu $10,$0,3000
    bne $9,$10,failed
    nop
    addiu $4,$0,24
    addiu $5,$0,1
    lui $6,%hi(buffer)
    addiu $6,$6,%lo(buffer)
    jal CdRead
    addu $7,$0,$0
    addiu $8,$0,1
    bne $2,$8,failed
    nop
    jal CdSync
    addiu $4,$0,1
    addiu $8,$0,1
    bne $2,$8,failed
    nop
    jal CdSync
    addu $4,$0,$0
    bne $2,$0,failed
    nop
    lw $9,0x6040($0)
    addiu $8,$0,1
    bne $9,$8,failed
    nop
    lui $8,%hi(buffer)
    lw $9,%lo(buffer)($8)
    lui $10,0x0302
    ori $10,$10,0x0100
    bne $9,$10,failed
    nop
    lui $4,%hi(file_path)
    addiu $4,$4,%lo(file_path)
    jal FileOpen
    addiu $5,$0,1
    bltz $2,failed
    nop
    sw $2,16($29)
    addu $4,$2,$0
    lui $5,%hi(buffer)
    addiu $5,$5,%lo(buffer)
    jal FileRead
    addiu $6,$0,4
    addiu $8,$0,4
    bne $2,$8,failed
    nop
    lui $8,%hi(buffer)
    lw $9,%lo(buffer)($8)
    lui $10,0x0302
    ori $10,$10,0x0100
    bne $9,$10,failed
    nop
    lw $4,16($29)
    addiu $5,$0,0
    jal FileSeek
    addiu $6,$0,2
    addiu $8,$0,3000
    bne $2,$8,failed
    nop
    lw $4,16($29)
    jal FileClose
    nop
    bne $2,$0,failed
    nop
    jal CdDiskReady
    addu $4,$0,$0
    addiu $8,$0,2
    bne $2,$8,failed
    nop
    jal CdGetDiskType
    nop
    addiu $8,$0,0x14
    bne $2,$8,failed
    nop
    addiu $4,$0,2
    addiu $5,$0,1
    lui $6,%hi(stream_ring)
    jal CdStInit
    addiu $6,$6,%lo(stream_ring)
    addiu $8,$0,1
    bne $2,$8,failed
    nop
    addiu $4,$0,24
    jal CdStStart
    addu $5,$0,$0
    addiu $8,$0,1
    bne $2,$8,failed
    nop
    jal CdStStat
    nop
    addiu $8,$0,0
    bne $2,$8,failed
    nop
    addiu $4,$0,3
    lui $5,%hi(buffer)
    addiu $5,$5,%lo(buffer)
    addiu $6,$0,1
    lui $7,%hi(stream_error)
    jal CdStRead
    addiu $7,$7,%lo(stream_error)
    addiu $8,$0,3
    bne $2,$8,failed
    nop
    lui $8,%hi(buffer+4096)
    lw $9,%lo(buffer+4096)($8)
    lui $10,0x6574
    ori $10,$10,0x616c
    bne $9,$10,failed
    nop
    lui $8,%hi(stream_error)
    lw $9,%lo(stream_error)($8)
    nop
    bne $9,$0,failed
    nop
    jal CdStSeekF
    addiu $4,$0,24
    addiu $8,$0,1
    bne $2,$8,failed
    nop
    addiu $4,$0,1
    lui $5,%hi(buffer)
    addiu $5,$5,%lo(buffer)
    addiu $6,$0,1
    lui $7,%hi(stream_error)
    jal CdStRead
    addiu $7,$7,%lo(stream_error)
    addiu $8,$0,1
    bne $2,$8,failed
    nop
    jal CdStStop
    nop
    addiu $8,$0,1
    bne $2,$8,failed
    nop
    jal CdStStat
    nop
    bne $2,$0,failed
    nop
    addiu $4,$0,40
    addiu $5,$0,1
    lui $6,%hi(buffer)
    addiu $6,$6,%lo(buffer)
    jal CdRead
    addu $7,$0,$0
    bne $2,$0,failed
    nop
    jal CdGetError
    nop
    addiu $8,$0,0x30
    bne $2,$8,failed
    nop
    lui $8,%hi(buffer)
    lw $9,%lo(buffer)($8)
    lui $10,0x0302
    ori $10,$10,0x0100
    bne $9,$10,failed
    nop
    addu $2,$0,$0
    b finish
    nop
failed:
    addiu $2,$0,1
finish:
    lw $31,28($29)
    nop
    jr $31
    addiu $29,$29,32
callback:
    jr $31
    sw $4,0x6040($0)
.balign 4
.word 0x41e00000,0,0x101
.ascii "cdvdman\0"
.macro import name, ordinal
\name:
.word 0x03e00008,(0x24000000 | \ordinal)
.endm
import CdInit,4
import CdRead,6
import CdGetError,8
import CdSearchFile,10
import CdSync,11
import CdGetDiskType,12
import CdDiskReady,13
import CdCallback,37
import CdStInit,56
import CdStRead,57
import CdStStart,59
import CdStStat,60
import CdStStop,61
import CdStSeekF,77
.word 0,0
.word 0x41e00000,0,0x101
.ascii "ioman\0\0\0"
import FileOpen,4
import FileClose,5
import FileRead,6
import FileSeek,8
.word 0,0
.data
path: .asciz "\\FILE.BIN;1"
file_path: .asciz "cdrom0:\\FILE.BIN;1"
.bss
.balign 16
info: .space 32
buffer: .space 6144
stream_error: .space 4
.balign 16
stream_ring: .space 4096
