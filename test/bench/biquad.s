@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
.macro quantize value
  ubfx lr,\value,#15,#1
  add \value,r12
  add \value,lr
  ssat \value,#16,\value,asr #15
.endm
@ r0 input, r1 output, r2 samples, r3 block count, r8/r9 coefficients/state
block:
  mov.w r2,#1024
sample:
  ldr r4,[r0],#4
  mov r5,r8
  mov r6,r9
  movs r7,#4
stage:
  ldr r10,[r6]
  lsl.w r10,r10,#15
  ldr r11,[r5]
  mla r10,r4,r11,r10
  quantize r10
  ldr r11,[r6,#4]
  lsl.w r11,r11,#15
  ldr lr,[r5,#4]
  mla r11,r4,lr,r11
  ldr lr,[r5,#12]
  mls r11,r10,lr,r11
  quantize r11
  str r11,[r6],#4
  ldr lr,[r5,#8]
  mul r11,r4,lr
  ldr lr,[r5,#16]
  mls r11,r10,lr,r11
  quantize r11
  str r11,[r6],#4
  mov r4,r10
  add.w r5,r5,#20
  subs r7,#1
  bne stage
  str r4,[r1],#4
  subs r2,#1
  bne sample
  subs r3,#1
  bne block
  wfi
