    .set noreorder
    .set noat
    .macro ADDRESS reg, symbol
    lui     \reg, %hi(\symbol)
    addiu   \reg, \reg, %lo(\symbol)
    .endm
    .macro WORD reg, bits
    lui     \reg, ((\bits >> 16) & 0xffff)
    ori     \reg, \reg, (\bits & 0xffff)
    .endm
    .macro FLOAT reg, bits
    WORD $t0, \bits
    mtc1    $t0, \reg
    .endm
    .macro PRINT symbol
    ADDRESS $a0, \symbol
    jal     serial_puts
    nop
    .endm
    # Report both raw words before comparison, including on a failed probe.
    .macro CHECK name, expected
    ADDRESS $a0, actual
    mtc1    $a1, $f30
    swc1    $f30, 0($a0)
    PRINT label_\@
    ADDRESS $a0, actual
    jal     serial_hex32
    nop
    PRINT expected_label
    ADDRESS $a0, expected_\@
    jal     serial_hex32
    nop
    PRINT newline
    ADDRESS $t0, actual
    lw      $t0, 0($t0)
    WORD $t1, \expected
    beq     $t0, $t1, check_done_\@
    nop
    addiu   $s0, $s0, 1
check_done_\@:
    .pushsection .rodata.cop1, "a", @progbits
label_\@:
    .asciz "\name actual=0x"
    .balign 4
expected_\@:
    .word \expected
    .popsection
    .endm
    .macro RESULT name, expected
    mfc1    $a1, $f3
    CHECK \name, \expected
    .endm
    .macro ACC_RESULT name, expected
    mtc1    $zero, $f4
    madd.s  $f3, $f4, $f4
    RESULT \name, \expected
    .endm
    .macro FLAGS name, expected
    cfc1    $a1, $31
    CHECK \name, \expected
    .endm

    .text
    .balign 4
    .globl serial_main
    .type serial_main, @function
serial_main:
    or      $s7, $ra, $zero
    or      $s0, $zero, $zero
    ctc1    $zero, $31
    FLOAT $f1, 0x3f800000
    FLOAT $f2, 0x40000000
    add.s   $f3, $f1, $f2
    RESULT ADD.S, 0x40400000
    sub.s   $f3, $f2, $f1
    RESULT SUB.S, 0x3f800000
    mul.s   $f3, $f1, $f2
    RESULT MUL.S, 0x40000000
    div.s   $f3, $f2, $f1
    RESULT DIV.S, 0x40000000
    FLOAT $f5, 0x40800000
    sqrt.s  $f3, $f5
    RESULT SQRT.S, 0x40000000
    rsqrt.s $f3, $f5, $f5
    RESULT RSQRT.S, 0x40000000
    FLOAT $f5, 0xc0000000
    abs.s   $f3, $f5
    RESULT ABS.S, 0x40000000
    neg.s   $f3, $f2
    RESULT NEG.S, 0xc0000000
    FLOAT $f5, 0x7f800000
    mov.s   $f3, $f5
    RESULT MOV.S, 0x7f800000
    mfc1    $a1, $f5
    CHECK MTC1.MFC1, 0x7f800000
    FLOAT $f5, 7
    cvt.s.w $f3, $f5
    RESULT CVT.S.W, 0x40e00000
    FLOAT $f5, 0x40600000
    cvt.w.s $f3, $f5
    RESULT CVT.W.S, 3
    max.s   $f3, $f1, $f2
    RESULT MAX.S, 0x40000000
    min.s   $f3, $f1, $f2
    RESULT MIN.S, 0x3f800000
    adda.s  $f1, $f2
    ACC_RESULT ADDA.S, 0x40400000
    suba.s  $f2, $f1
    ACC_RESULT SUBA.S, 0x3f800000
    mula.s  $f1, $f2
    ACC_RESULT MULA.S, 0x40000000
    madd.s  $f3, $f1, $f2
    RESULT MADD.S, 0x40800000
    msub.s  $f3, $f1, $f2
    RESULT MSUB.S, 0
    madda.s $f1, $f2
    ACC_RESULT MADDA.S, 0x40800000
    msuba.s $f1, $f2
    ACC_RESULT MSUBA.S, 0x40000000
    ctc1    $zero, $31
    FLAGS CTC1.CFC1, 0x01000001
    c.eq.s  $f1, $f1
    FLAGS C.EQ.S, 0x01800001
    c.le.s  $f1, $f2
    FLAGS C.LE.S, 0x01800001
    c.lt.s  $f1, $f2
    FLAGS C.LT.S, 0x01800001
    c.f.s   $f1, $f2
    FLAGS C.F.S, 0x01000001
    or      $a1, $zero, $zero
    bc1f    1f
    addiu   $a1, $a1, 1
    addiu   $a1, $a1, 2
1:
    CHECK BC1F, 1
    c.eq.s  $f1, $f1
    or      $a1, $zero, $zero
    bc1t    2f
    addiu   $a1, $a1, 1
    addiu   $a1, $a1, 2
2:
    CHECK BC1T, 1
    or      $a1, $zero, $zero
    bc1fl   3f
    addiu   $a1, $a1, 1
    addiu   $a1, $a1, 2
3:
    CHECK BC1FL, 2
    c.f.s   $f1, $f2
    or      $a1, $zero, $zero
    bc1tl   4f
    addiu   $a1, $a1, 1
    addiu   $a1, $a1, 2
4:
    CHECK BC1TL, 2
    ADDRESS $t0, raw_input
    lwc1    $f3, 0($t0)
    RESULT LWC1.SWC1, 0xff800001
    # Arithmetic consumes a saturated value while the raw move above does not.
    FLOAT $f5, 0x7f800000
    mtc1    $zero, $f4
    add.s   $f3, $f5, $f4
    RESULT SATURATE, 0x7f7fffff
    beq     $s0, $zero, success
    nop
    PRINT failed
    beq     $zero, $zero, finish
    nop
success:
    PRINT passed
finish:
    or      $v0, $s0, $zero
    jr      $s7
    nop
    .size serial_main, . - serial_main

    .section .rodata.cop1, "a", @progbits
expected_label: .asciz " expected=0x"
newline: .asciz "\r\n"
passed: .asciz "COP1 PASS\r\n"
failed: .asciz "COP1 FAIL\r\n"
    .balign 4
raw_input: .word 0xff800001
    .section .bss.cop1, "aw", @nobits
    .balign 4
actual: .space 4
    .section .note.GNU-stack, "", @progbits
