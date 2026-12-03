    .set noreorder
    .set noat
    .section .rodata.overlay_v1,"a",@progbits
    .balign 4
    .globl overlay_source_v1
    .type overlay_source_v1,@object
overlay_source_v1:
    .word 0x24020015,0x03e00008,0x00000000
    .size overlay_source_v1,.-overlay_source_v1
    .section .rodata.overlay_v2,"a",@progbits
    .balign 4
    .globl overlay_source_v2
    .type overlay_source_v2,@object
overlay_source_v2:
    .word 0x2402002a,0x03e00008,0x00000000
    .size overlay_source_v2,.-overlay_source_v2
    .section .rodata.overlay_v3,"a",@progbits
    .balign 4
    .globl overlay_source_v3
    .type overlay_source_v3,@object
overlay_source_v3:
    .word 0x2402003f,0x03e00008,0x00000000
    .size overlay_source_v3,.-overlay_source_v3
    .section .note.GNU-stack,"",@progbits
