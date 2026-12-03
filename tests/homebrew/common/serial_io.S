    .set noreorder
    .set noat

    .macro SERIAL_BYTE character
    lui     $t0, 0x1001
1:
    lw      $t2, -0xed0($t0)
    andi    $t2, $t2, 0xf000
    ori     $t3, $zero, 0x8000
    beq     $t2, $t3, 1b
    nop
    sb      \character, -0xe80($t0)
    .endm

    .text
    .balign 4
    .globl serial_puts
    .type serial_puts, @function
serial_puts:
2:
    lb      $t1, 0($a0)
    beq     $t1, $zero, 3f
    nop
    SERIAL_BYTE $t1
    addiu   $a0, $a0, 1
    beq     $zero, $zero, 2b
    nop
3:
    jr      $ra
    nop
    .size serial_puts, . - serial_puts

    # a0 points to four little-endian bytes; emit eight hexadecimal digits.
    # Keep the EE instructions within the current scalar native subset.
    .globl serial_hex32
    .type serial_hex32, @function
serial_hex32:
    addiu   $9, $a0, 3
    addiu   $10, $a0, -1
    lui     $t8, %hi(hex_digits)
    addiu   $t8, $t8, %lo(hex_digits)
4:
    lb      $8, 0($9)
    or      $v1, $zero, $zero
    .macro HIGH_BIT mask, weight
    andi    $t0, $8, \mask
    beq     $t0, $zero, 5f
    nop
    addiu   $v1, $v1, \weight
5:
    .endm
    HIGH_BIT 0x80, 8
    HIGH_BIT 0x40, 4
    HIGH_BIT 0x20, 2
    HIGH_BIT 0x10, 1
    # The table is 16-byte aligned, so OR selects its low nibble safely.
    or      $t1, $t8, $v1
    lb      $t1, 0($t1)
    SERIAL_BYTE $t1
    andi    $v1, $8, 15
    or      $t1, $t8, $v1
    lb      $t1, 0($t1)
    SERIAL_BYTE $t1
    addiu   $9, $9, -1
    bne     $9, $10, 4b
    nop
    jr      $ra
    nop
    .size serial_hex32, . - serial_hex32

    .section .rodata.serial_hex, "a", @progbits
    .balign 16
hex_digits:
    .ascii "0123456789abcdef"
    .section .note.GNU-stack, "", @progbits
