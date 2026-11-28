/* HP1 only. Aligned SRAM pointers; a3 is a positive multiple of four.
 * Widened input is -32768..32767. Difference is -65535..65535; each
 * accumulator lane is <= 240*65535, so saturating s32 ops never saturate.
 * No QACC/SAR/CFG changes. FreeRTOS preserves the task's PIE context.
 */
    .text
    .align 4
    .global djlink_audio_picola_sad32_pie
    .type djlink_audio_picola_sad32_pie, @function
djlink_audio_picola_sad32_pie:
    esp.xorq q3, q3, q3
1:
    esp.vld.128.ip q0, a0, 16
    esp.vld.128.ip q1, a1, 16
    esp.vsub.s32 q2, q0, q1
    esp.vabs.32 q2, q2
    esp.vadd.s32 q3, q3, q2
    addi a3, a3, -4
    bnez a3, 1b
    esp.vst.128.ip q3, a2, 0
    ret
    .size djlink_audio_picola_sad32_pie, .-djlink_audio_picola_sad32_pie
