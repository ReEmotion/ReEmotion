.set noreorder
.text
.macro marker name, kind
.balign 4
.global \name
.type \name,@function
\name:
    jr $ra
    ori $zero,$zero,\kind
.size \name,.-\name
.endm
# Distinct owned guest PCs for the existing optional AOT --profiling-point
# pass. These do not read a host clock or add a Runtime import by themselves.
marker pss_decode_begin,1
marker pss_decode_end,2
marker pss_display_begin,3
marker pss_display_end,4
marker pss_audio_begin,5
marker pss_audio_end,6
marker pss_retry_begin,7
marker pss_retry_end,8
marker pss_vblank_begin,9
marker pss_vblank_end,10
marker pss_movie_begin,11
marker pss_movie_end,12
.section .note.GNU-stack,"",@progbits
