/* SPDX-License-Identifier: GPL-3.0-only */
.syntax unified
.arm
.text
.align 2
.global dsp_cascade_channel
.type dsp_cascade_channel, %function
/* r0 stage, r1 first interleaved sample, r2 nonzero frames, r3 channel.
 * Keep all five coefficients and both pairs of history samples in registers. */
dsp_cascade_channel:
    push    {r4-r11, lr}
    add     ip, r0, #52
    add     ip, ip, r3, lsl #2
    add     lr, r0, #20
    add     lr, lr, r3, lsl #4
    push    {ip, lr}
    ldm     lr, {r7-r10}            @ x1, x2, y1, y2
    ldr     r11, [ip]               @ 24-bit error
    mov     lr, r0
    mov     r0, r1
    mov     r1, r2
    ldm     lr, {r2-r6}             @ b0, b1, b2, a1, a2
    /* Alternate the histories: the old x2 and y2 become the new x and y. */
.macro sample x1, x2, y1, y2
    mov     ip, #0
    smlal   r11, ip, \x2, r4
    ldr     \x2, [r0]
    smlal   r11, ip, \x1, r3
    smlal   r11, ip, \x2, r2
    smlal   r11, ip, \y1, r5
    smlal   r11, ip, \y2, r6
    mov     \y2, ip, lsl #8
    cmp     ip, \y2, asr #8
    orr     \y2, \y2, r11, lsr #24
    bic     r11, r11, #0xff000000
    bne     .Lclip\@
.Lstore\@:
    str     \y2, [r0], #8
    .subsection 1
.Lclip\@:
    mvn     \y2, #0x80000000
    eor     \y2, \y2, ip, asr #31
    mov     r11, #0x800000
    b       .Lstore\@
    .previous
.endm
    tst     r1, #1
    beq     2f
    sample  r7, r8, r9, r10
    subs    r1, r1, #1
    /* Put the histories in their even-frame registers. */
    mov     lr, r7
    mov     r7, r8
    mov     r8, lr
    mov     lr, r9
    mov     r9, r10
    mov     r10, lr
    beq     3f
2:
    sample  r7, r8, r9, r10
    sample  r8, r7, r10, r9
    subs    r1, r1, #2
    bne     2b
3:
    pop     {ip, lr}
    stm     lr, {r7-r10}
    str     r11, [ip]
    pop     {r4-r11, pc}
.size dsp_cascade_channel, .-dsp_cascade_channel
