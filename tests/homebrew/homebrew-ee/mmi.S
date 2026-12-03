    .set noreorder
    .set noat
    .set nomacro
    .macro ADDRESS reg, symbol
    lui \reg,%hi(\symbol)
    addiu \reg,\reg,%lo(\symbol)
    .endm
    .macro CASE name, sa, instruction:vararg
    ADDRESS $s1, input_\name
    lq $8,0($s1)
    lq $9,16($s1)
    lq $11,32($s1)
    pmtlo $11
    lq $11,48($s1)
    pmthi $11
    lq $10,64($s1)
    mtsab $zero,\sa
    nop
    nop
    nop
    .globl mmi_probe_\name
mmi_probe_\name:
    \instruction
    nop
    nop
    nop
    ADDRESS $s1, actual
    sq $10,0($s1)
    pmflo $12
    sq $12,16($s1)
    pmfhi $12
    sq $12,32($s1)
    mfsa $12
    sw $12,48($s1)
    ADDRESS $a0, name_\name
    ADDRESS $s2, input_\name
    addiu $s2,$s2,80
    jal report_case
    nop
    .endm
    .text
    .globl serial_main
serial_main:
    or $s7,$ra,$zero
    or $s0,$zero,$zero

    CASE MADD,3,madd $10,$8,$9
    CASE MADDU,3,maddu $10,$8,$9
    CASE PLZCW,3,plzcw $10,$8
    CASE MFHI1,3,mfhi1 $10
    CASE MTHI1,3,mthi1 $8
    CASE MFLO1,3,mflo1 $10
    CASE MTLO1,3,mtlo1 $8
    CASE MULT1,3,mult1 $10,$8,$9
    CASE MULTU1,3,multu1 $10,$8,$9
    CASE DIV1,3,div1 $zero,$8,$9
    CASE DIVU1,3,divu1 $zero,$8,$9
    CASE MADD1,3,madd1 $10,$8,$9
    CASE MADDU1,3,maddu1 $10,$8,$9
    CASE PMFHL_LW,3,pmfhl.lw $10
    CASE PMFHL_UW,3,pmfhl.uw $10
    CASE PMFHL_SLW,3,pmfhl.slw $10
    CASE PMFHL_LH,3,pmfhl.lh $10
    CASE PMFHL_SH,3,pmfhl.sh $10
    CASE PMTHL_LW,3,pmthl.lw $8
    CASE PSLLH,3,psllh $10,$9,3
    CASE PSRLH,3,psrlh $10,$9,3
    CASE PSRAH,3,psrah $10,$9,3
    CASE PSLLW,3,psllw $10,$9,3
    CASE PSRLW,3,psrlw $10,$9,3
    CASE PSRAW,3,psraw $10,$9,3
    CASE PADDW,3,paddw $10,$8,$9
    CASE PSUBW,3,psubw $10,$8,$9
    CASE PCGTW,3,pcgtw $10,$8,$9
    CASE PMAXW,3,pmaxw $10,$8,$9
    CASE PADDH,3,paddh $10,$8,$9
    CASE PSUBH,3,psubh $10,$8,$9
    CASE PCGTH,3,pcgth $10,$8,$9
    CASE PMAXH,3,pmaxh $10,$8,$9
    CASE PADDB,3,paddb $10,$8,$9
    CASE PSUBB,3,psubb $10,$8,$9
    CASE PCGTB,3,pcgtb $10,$8,$9
    CASE PADDSW,3,paddsw $10,$8,$9
    CASE PSUBSW,3,psubsw $10,$8,$9
    CASE PEXTLW,3,pextlw $10,$8,$9
    CASE PPACW,3,ppacw $10,$8,$9
    CASE PADDSH,3,paddsh $10,$8,$9
    CASE PSUBSH,3,psubsh $10,$8,$9
    CASE PEXTLH,3,pextlh $10,$8,$9
    CASE PPACH,3,ppach $10,$8,$9
    CASE PADDSB,3,paddsb $10,$8,$9
    CASE PSUBSB,3,psubsb $10,$8,$9
    CASE PEXTLB,3,pextlb $10,$8,$9
    CASE PPACB,3,ppacb $10,$8,$9
    CASE PEXT5,3,pext5 $10,$9
    CASE PPAC5,3,ppac5 $10,$9
    CASE PABSW,3,pabsw $10,$9
    CASE PCEQW,3,pceqw $10,$8,$9
    CASE PMINW,3,pminw $10,$8,$9
    CASE PADSBH,3,padsbh $10,$8,$9
    CASE PABSH,3,pabsh $10,$9
    CASE PCEQH,3,pceqh $10,$8,$9
    CASE PMINH,3,pminh $10,$8,$9
    CASE PCEQB,3,pceqb $10,$8,$9
    CASE PADDUW,3,padduw $10,$8,$9
    CASE PSUBUW,3,psubuw $10,$8,$9
    CASE PEXTUW,3,pextuw $10,$8,$9
    CASE PADDUH,3,padduh $10,$8,$9
    CASE PSUBUH,3,psubuh $10,$8,$9
    CASE PEXTUH,3,pextuh $10,$8,$9
    CASE PADDUB,3,paddub $10,$8,$9
    CASE PSUBUB,3,psubub $10,$8,$9
    CASE PEXTUB,3,pextub $10,$8,$9
    CASE QFSRV,3,qfsrv $10,$8,$9
    CASE PMADDW,3,pmaddw $10,$8,$9
    CASE PSLLVW,3,psllvw $10,$9,$8
    CASE PSRLVW,3,psrlvw $10,$9,$8
    CASE PMSUBW,3,pmsubw $10,$8,$9
    CASE PMFHI,3,pmfhi $10
    CASE PMFLO,3,pmflo $10
    CASE PINTH,3,pinth $10,$8,$9
    CASE PMULTW,3,pmultw $10,$8,$9
    CASE PDIVW,3,pdivw $8,$9
    CASE PCPYLD,3,pcpyld $10,$8,$9
    CASE PMADDH,3,pmaddh $10,$8,$9
    CASE PHMADH,3,phmadh $10,$8,$9
    CASE PAND,3,pand $10,$8,$9
    CASE PXOR,3,pxor $10,$8,$9
    CASE PMSUBH,3,pmsubh $10,$8,$9
    CASE PHMSBH,3,phmsbh $10,$8,$9
    CASE PEXEH,3,pexeh $10,$9
    CASE PREVH,3,prevh $10,$9
    CASE PMULTH,3,pmulth $10,$8,$9
    CASE PDIVBW,3,pdivbw $8,$9
    CASE PEXEW,3,pexew $10,$9
    CASE PROT3W,3,prot3w $10,$9
    CASE PMADDUW,3,pmadduw $10,$8,$9
    CASE PSRAVW,3,psravw $10,$9,$8
    CASE PMTHI,3,pmthi $8
    CASE PMTLO,3,pmtlo $8
    CASE PINTEH,3,pinteh $10,$8,$9
    CASE PMULTUW,3,pmultuw $10,$8,$9
    CASE PDIVUW,3,pdivuw $8,$9
    CASE PCPYUD,3,pcpyud $10,$8,$9
    CASE POR,3,por $10,$8,$9
    CASE PNOR,3,pnor $10,$8,$9
    CASE PEXCH,3,pexch $10,$9
    CASE PCPYH,3,pcpyh $10,$9
    CASE PEXCW,3,pexcw $10,$9
    CASE MFSA,3,mfsa $10
    CASE MTSA,3,mtsa $8
    CASE MTSAB,3,mtsab $8,3
    CASE MTSAH,3,mtsah $8,3
    CASE PADDSW_BOUNDARY,3,paddsw $10,$8,$9
    CASE PSUBSW_BOUNDARY,3,psubsw $10,$8,$9
    CASE PADDUW_BOUNDARY,3,padduw $10,$8,$9
    CASE PABSW_BOUNDARY,3,pabsw $10,$9
    CASE PDIVW_BOUNDARY,3,pdivw $8,$9
    CASE PDIVUW_BOUNDARY,3,pdivuw $8,$9
    CASE QFSRV_SA0,0,qfsrv $10,$8,$9
    CASE QFSRV_SA8,8,qfsrv $10,$8,$9
    CASE QFSRV_SA15,15,qfsrv $10,$8,$9
    CASE PADDSB_LANE_EDGES,3,paddsb $10,$8,$9
    CASE PSUBSB_LANE_EDGES,3,psubsb $10,$8,$9
    CASE PADDUB_LANE_EDGES,3,paddub $10,$8,$9
    CASE PSUBUB_LANE_EDGES,3,psubub $10,$8,$9
    CASE PCGTB_LANE_EDGES,3,pcgtb $10,$8,$9
    CASE PCEQB_LANE_EDGES,3,pceqb $10,$8,$9
    CASE PADDSH_LANE_EDGES,3,paddsh $10,$8,$9
    CASE PSUBSH_LANE_EDGES,3,psubsh $10,$8,$9
    CASE PADDUH_LANE_EDGES,3,padduh $10,$8,$9
    CASE PSUBUH_LANE_EDGES,3,psubuh $10,$8,$9
    CASE PCGTH_LANE_EDGES,3,pcgth $10,$8,$9
    CASE PCEQH_LANE_EDGES,3,pceqh $10,$8,$9
    CASE PABSH_MINIMUM,3,pabsh $10,$9
    CASE PADDSW_LANE_EDGES,3,paddsw $10,$8,$9
    CASE PSUBSW_LANE_EDGES,3,psubsw $10,$8,$9
    CASE PADDUW_LANE_EDGES,3,padduw $10,$8,$9
    CASE PSUBUW_LANE_EDGES,3,psubuw $10,$8,$9
    CASE PCGTW_LANE_EDGES,3,pcgtw $10,$8,$9
    CASE PCEQW_LANE_EDGES,3,pceqw $10,$8,$9
    CASE PABSW_MINIMUM,3,pabsw $10,$9
    CASE PEXTLB_ORDER,3,pextlb $10,$8,$9
    CASE PEXTUB_ORDER,3,pextub $10,$8,$9
    CASE PPACB_ORDER,3,ppacb $10,$8,$9
    CASE PEXTLH_ORDER,3,pextlh $10,$8,$9
    CASE PEXTUH_ORDER,3,pextuh $10,$8,$9
    CASE PPACH_ORDER,3,ppach $10,$8,$9
    CASE PEXEH_ORDER,3,pexeh $10,$9
    CASE PREVH_ORDER,3,prevh $10,$9
    CASE PEXCH_ORDER,3,pexch $10,$9
    CASE PCPYH_ORDER,3,pcpyh $10,$9
    CASE PINTH_ORDER,3,pinth $10,$8,$9
    CASE PINTEH_ORDER,3,pinteh $10,$8,$9
    CASE PEXT5_FIELDS,3,pext5 $10,$9
    CASE PPAC5_FIELDS,3,ppac5 $10,$9
    CASE PSLLH_MASK31,3,psllh $10,$9,31
    CASE PSRLH_MASK31,3,psrlh $10,$9,31
    CASE PSRAH_MASK31,3,psrah $10,$9,31
    CASE PSLLW_MASK31,3,psllw $10,$9,31
    CASE PSRLW_MASK31,3,psrlw $10,$9,31
    CASE PSRAW_MASK31,3,psraw $10,$9,31
    CASE PMADDW_CARRY,3,pmaddw $10,$8,$9
    CASE PMSUBW_CARRY,3,pmsubw $10,$8,$9
    CASE PMADDUW_CARRY,3,pmadduw $10,$8,$9
    CASE PMFHL_SH_CLAMP,3,pmfhl.sh $10
    CASE PMFHL_SLW_CLAMP,3,pmfhl.slw $10
    CASE PDIVBW_NEGATIVE,3,pdivbw $8,$9
    CASE MTSA_RESTORE,3,mtsa $8
    jal scalar_suite
    nop
    addu $s0,$s0,$v0
    jal vif_suite
    nop
    addu $s0,$s0,$v0
    ADDRESS $a0, suite_pass
    bne $s0,$zero,suite_failed
    nop
    jal serial_puts
    nop
    beq $zero,$zero,suite_done
    nop
suite_failed:
    ADDRESS $a0,suite_fail
    jal serial_puts
    nop
suite_done:
    or $v0,$s0,$zero
    jr $s7
    nop

# s1/s2 borrow the saved actual and literal expected arrays. Printing never
# rereads CPU accumulator state; all thirteen words were captured beforehand.
report_case:
    or $s6,$ra,$zero
    jal serial_puts
    nop
    or $s3,$zero,$zero
    or $s4,$zero,$zero
report_actual:
    or $a0,$s1,$zero
    jal serial_hex32
    nop
    lw $t0,0($s1)
    lw $t1,0($s2)
    beq $t0,$t1,word_equal
    nop
    addiu $s4,$s4,1
word_equal:
    addiu $s1,$s1,4
    addiu $s2,$s2,4
    addiu $s3,$s3,1
    addiu $t0,$zero,13
    beq $s3,$t0,actual_done
    nop
    ADDRESS $a0,space
    jal serial_puts
    nop
    beq $zero,$zero,report_actual
    nop
actual_done:
    ADDRESS $a0,expected_label
    jal serial_puts
    nop
    addiu $s2,$s2,-52
    or $s3,$zero,$zero
report_expected:
    or $a0,$s2,$zero
    jal serial_hex32
    nop
    addiu $s2,$s2,4
    addiu $s3,$s3,1
    addiu $t0,$zero,13
    beq $s3,$t0,expected_done
    nop
    ADDRESS $a0,space
    jal serial_puts
    nop
    beq $zero,$zero,report_expected
    nop
expected_done:
    ADDRESS $a0,case_pass
    beq $s4,$zero,case_done
    nop
    addiu $s0,$s0,1
    ADDRESS $a0,case_fail
case_done:
    jal serial_puts
    nop
    jr $s6
    nop
    .section .rodata.mmi,"a",@progbits
space: .asciz " "
expected_label: .asciz " expected="
case_pass: .asciz " PASS\r\n"
case_fail: .asciz " FAIL\r\n"
suite_pass: .asciz "EE/MMI suite PASS\r\n"
suite_fail: .asciz "EE/MMI suite FAIL\r\n"
    .section .bss.mmi,"aw",@nobits
    .balign 16
actual: .space 64
    .section .note.GNU-stack,"",@progbits

    .section .rodata.mmi,"a",@progbits
#define MMI_CASE(name, encoding, sa, ...) .balign 16; input_##name:; .word __VA_ARGS__; name_##name:; .ascii #name; .asciz " actual=";
#include "mmi_cases.def"
#undef MMI_CASE
