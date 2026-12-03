    .set noreorder
    .set noat
    .set nomacro
    .section .text.decoder, "ax", @progbits
    .balign 4

    # Ordered decoder vectors, not a runnable function. All operands are explicit.
    # Keep branches local and jumps constant so extraction requires no relocation.
    lui     $2, 0x8000
    addiu   $3, $4, -32768
    ori     $5, $6, 0xffff
    lw      $7, -4($8)
    andi    $9, $10, 0x1234
    beq     $11, $12, 1f
    sll     $13, $14, 31
    sb      $15, 4($16)
    lb      $17, -1($18)
1:  bne     $19, $20, 1b
    jr      $31
    or      $21, $22, $23
    jal     0x00100000

    # Real instructions whose textual aliases include nop, move, li, b and bnez.
    sll     $0, $0, 0
    or      $2, $31, $0
    addiu   $31, $0, 32767
    ori     $0, $0, 0
2:  beq     $0, $0, 2b
    bne     $31, $0, 2b
    sll     $31, $0, 0
    lui     $0, 0xffff
    lw      $0, -32768($31)
    sb      $31, 32767($0)
    lb      $31, 0($0)

    # code20 is independent of the kernel service number stored in $v1.
    syscall 0
    syscall 1
    syscall 0x80000
    syscall 0xfffff

    # EE system/control instructions; still not a runnable sequence.
    mfc0    $26, $15
    mtc0    $26, $16
    slti    $1, $26, 89
    sw      $2, 0($3)
    sync.l
    sync.p
    cache   7, 0($8)
    tlbwi
    jalr    $31, $26
    bltz    $2, 3f
    sll     $0, $0, 0
3:
    # Expanded EE instruction families. Expected words are literal C++ vectors.
    addu $2, $3, $4
    subu $2, $3, $4
    and $2, $3, $4
    xor $2, $3, $4
    nor $2, $3, $4
    slt $2, $3, $4
    sltu $2, $3, $4
    daddu $2, $3, $4
    dsubu $2, $3, $4
    movz $2, $3, $4
    movn $2, $3, $4
    mult $2, $3, $4
    multu $2, $3, $4
    por $2, $3, $4
    mult1 $2, $3, $4
    multu1 $2, $3, $4
    div $0, $3, $4
    divu $0, $3, $4
    div1 $0, $3, $4
    divu1 $0, $3, $4
    mfhi $2
    mflo $2
    mfhi1 $2
    mflo1 $2
    mtlo $3
    srl $2, $4, 7
    sra $2, $4, 7
    dsll $2, $4, 7
    dsrl $2, $4, 7
    dsra $2, $4, 7
    dsll32 $2, $4, 7
    dsrl32 $2, $4, 7
    dsra32 $2, $4, 7
    sllv $2, $4, $3
    srlv $2, $4, $3
    srav $2, $4, $3
    dsllv $2, $4, $3
    dsrlv $2, $4, $3
    dsrav $2, $4, $3
    addi $2, $3, -1
    daddiu $2, $3, -1
    sltiu $2, $3, -1
    xori $2, $3, 0xffff
    lbu $2, -1($3)
    lh $2, -1($3)
    lhu $2, -1($3)
    ld $2, -1($3)
    sd $2, -1($3)
    sh $2, -1($3)
    lq $2, -16($3)
    sq $2, -16($3)
    lwc1 $f2, -1($3)
    swc1 $f2, -1($3)
    5: bgez $3, 5b
    5: bgezal $3, 5b
    5: bgtz $3, 5b
    5: blez $3, 5b
    5: beql $3, $4, 5b
    5: bnel $3, $4, 5b
    j 0x00100000
    break 0, 7


    padduw $2, $3, $4
    mthi $3
    mthi1 $3
    mtlo1 $3
    mtsa $3

    di
    ei
    eret

    cfc2 $2, $vi28
    cfc2.i $2, $vi1
    ctc2 $4, $vi28
    qmfc2 $3, $vf1
    qmtc2.i $3, $vf1
    vsub.xyzw $vf1, $vf0, $vf0
    vadd.xyzw $vf3, $vf1, $vf2
    vmul.xyzw $vf3, $vf1, $vf2
    vmax.xyzw $vf3, $vf1, $vf2
    vmini.xyzw $vf3, $vf1, $vf2
    visub $vi3, $vi1, $vi2
    viand $vi3, $vi1, $vi2
    vior $vi3, $vi1, $vi2
    vsqi.xyzw $vf1, ($vi1++)
    viswr.x $vi0, ($vi1)
    viadd $vi1, $vi0, $vi0
    mfc1 $2, $f3
    mtc1 $2, $f3
    cfc1 $2, $31
    ctc1 $2, $31
    adda.s $f0, $f1
    lwu $2, -1($3)
    ldl $2, 7($3)
    ldr $2, 0($3)
    lwl $2, 3($3)
    lwr $2, 0($3)
    sdl $2, 7($3)
    sdr $2, 0($3)
    swl $2, 3($3)
    swr $2, 0($3)

    # Complete EE COP1 arithmetic, accumulator, compare, conversion and branches.
    add.s $f2, $f3, $f4
    sub.s $f2, $f3, $f4
    mul.s $f2, $f3, $f4
    div.s $f2, $f3, $f4
    sqrt.s $f2, $f4
    abs.s $f2, $f3
    mov.s $f2, $f3
    neg.s $f2, $f3
    rsqrt.s $f2, $f3, $f4
    suba.s $f3, $f4
    mula.s $f3, $f4
    madd.s $f2, $f3, $f4
    msub.s $f2, $f3, $f4
    madda.s $f3, $f4
    msuba.s $f3, $f4
    max.s $f2, $f3, $f4
    min.s $f2, $f3, $f4
    c.f.s $f3, $f4
    c.eq.s $f3, $f4
    c.lt.s $f3, $f4
    c.le.s $f3, $f4
    cvt.s.w $f2, $f3
    cvt.w.s $f2, $f3
7:  bc1f 7b
7:  bc1t 7b
7:  bc1fl 7b
7:  bc1tl 7b

    vcallms 0
    vcallms 8
    vcallmsr $vi27

    vmadd.xyzw $vf3, $vf1, $vf2
    vmsub.xyzw $vf3, $vf1, $vf2
    vadda.xyzw $ACC, $vf1, $vf2
    vsuba.xyzw $ACC, $vf1, $vf2
    vmula.xyzw $ACC, $vf1, $vf2
    vmadda.xyzw $ACC, $vf1, $vf2
    vmsuba.xyzw $ACC, $vf1, $vf2

    vaddx.xyzw $vf3, $vf1, $vf2x
    vaddy.xyzw $vf3, $vf1, $vf2y
    vaddz.xyzw $vf3, $vf1, $vf2z
    vaddw.xyzw $vf3, $vf1, $vf2w
    vsubx.xyzw $vf3, $vf1, $vf2x
    vsuby.xyzw $vf3, $vf1, $vf2y
    vsubz.xyzw $vf3, $vf1, $vf2z
    vsubw.xyzw $vf3, $vf1, $vf2w
    vmaddx.xyzw $vf3, $vf1, $vf2x
    vmaddy.xyzw $vf3, $vf1, $vf2y
    vmaddz.xyzw $vf3, $vf1, $vf2z
    vmaddw.xyzw $vf3, $vf1, $vf2w
    vmsubx.xyzw $vf3, $vf1, $vf2x
    vmsuby.xyzw $vf3, $vf1, $vf2y
    vmsubz.xyzw $vf3, $vf1, $vf2z
    vmsubw.xyzw $vf3, $vf1, $vf2w
    vmaxx.xyzw $vf3, $vf1, $vf2x
    vmaxy.xyzw $vf3, $vf1, $vf2y
    vmaxz.xyzw $vf3, $vf1, $vf2z
    vmaxw.xyzw $vf3, $vf1, $vf2w
    vminix.xyzw $vf3, $vf1, $vf2x
    vminiy.xyzw $vf3, $vf1, $vf2y
    vminiz.xyzw $vf3, $vf1, $vf2z
    vminiw.xyzw $vf3, $vf1, $vf2w
    vmulx.xyzw $vf3, $vf1, $vf2x
    vmuly.xyzw $vf3, $vf1, $vf2y
    vmulz.xyzw $vf3, $vf1, $vf2z
    vmulw.xyzw $vf3, $vf1, $vf2w
    vaddax.xyzw $ACC, $vf1, $vf2x
    vadday.xyzw $ACC, $vf1, $vf2y
    vaddaz.xyzw $ACC, $vf1, $vf2z
    vaddaw.xyzw $ACC, $vf1, $vf2w
    vsubax.xyzw $ACC, $vf1, $vf2x
    vsubay.xyzw $ACC, $vf1, $vf2y
    vsubaz.xyzw $ACC, $vf1, $vf2z
    vsubaw.xyzw $ACC, $vf1, $vf2w
    vmaddax.xyzw $ACC, $vf1, $vf2x
    vmadday.xyzw $ACC, $vf1, $vf2y
    vmaddaz.xyzw $ACC, $vf1, $vf2z
    vmaddaw.xyzw $ACC, $vf1, $vf2w
    vmsubax.xyzw $ACC, $vf1, $vf2x
    vmsubay.xyzw $ACC, $vf1, $vf2y
    vmsubaz.xyzw $ACC, $vf1, $vf2z
    vmsubaw.xyzw $ACC, $vf1, $vf2w
    vmulax.xyzw $ACC, $vf1, $vf2x
    vmulay.xyzw $ACC, $vf1, $vf2y
    vmulaz.xyzw $ACC, $vf1, $vf2z
    vmulaw.xyzw $ACC, $vf1, $vf2w

    vmulq.xyzw $vf3, $vf1, $Q
    vmaxi.xyzw $vf3, $vf1, $I
    vmuli.xyzw $vf3, $vf1, $I
    vminii.xyzw $vf3, $vf1, $I
    vaddq.xyzw $vf3, $vf1, $Q
    vmaddq.xyzw $vf3, $vf1, $Q
    vaddi.xyzw $vf3, $vf1, $I
    vmaddi.xyzw $vf3, $vf1, $I
    vsubq.xyzw $vf3, $vf1, $Q
    vmsubq.xyzw $vf3, $vf1, $Q
    vsubi.xyzw $vf3, $vf1, $I
    vmsubi.xyzw $vf3, $vf1, $I
    vmulaq.xyzw $ACC, $vf1, $Q
    vmulai.xyzw $ACC, $vf1, $I
    vaddaq.xyzw $ACC, $vf1, $Q
    vmaddaq.xyzw $ACC, $vf1, $Q
    vaddai.xyzw $ACC, $vf1, $I
    vmaddai.xyzw $ACC, $vf1, $I
    vsubaq.xyzw $ACC, $vf1, $Q
    vmsubaq.xyzw $ACC, $vf1, $Q
    vsubai.xyzw $ACC, $vf1, $I
    vmsubai.xyzw $ACC, $vf1, $I
    vdiv $Q, $vf1x, $vf2y
    # Installed GAS sets reserved fsf=1 for VSQRT. Use the manual's fsf=0.
    .word 0x4b0203bd # vsqrt Q,vf2.z
    vrsqrt $Q, $vf1w, $vf2x
    vwaitq
    vabs.xyzw $vf2, $vf1
    vftoi0.xyzw $vf2, $vf1
    vftoi4.xyzw $vf2, $vf1
    vftoi12.xyzw $vf2, $vf1
    vftoi15.xyzw $vf2, $vf1
    vitof0.xyzw $vf2, $vf1
    vitof4.xyzw $vf2, $vf1
    vitof12.xyzw $vf2, $vf1
    vitof15.xyzw $vf2, $vf1
    vmove.xyzw $vf2, $vf1
    vmr32.xyzw $vf2, $vf1
    vopmula.xyz $ACC, $vf1, $vf2
    vopmsub.xyz $vf3, $vf1, $vf2
    vnop
    viaddi $vi2, $vi1, -16
    vmfir.xyzw $vf2, $vi1
    vmtir $vi2, $vf1z
    vlqi.xyzw $vf2, ($vi1++)
    vlqd.xyzw $vf2, (--$vi1)
    vsqd.xyzw $vf1, (--$vi2)
    .word 0x4b020bfe # vilwr.x vi2,(vi1)x
    vrget.xyzw $vf2, $R
    vrnext.xyzw $vf2, $R
    vrinit $R, $vf1w
    vrxor $R, $vf1y
    vclipw.xyz $vf1, $vf2w

    bc0f . + 4
    bc0t .
    madd $3, $1, $2
    plzcw $3, $1
    pmfhl.lw $3
    teq $1, $2, 15

    .section .note.GNU-stack, "", @progbits
