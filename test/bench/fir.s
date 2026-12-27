@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
@ r8 points to the current input, r9 to taps, r10 to output.
@ r11 counts blocks, r12 is the half-LSB bias minus one.
block:
  mov.w r7,#1024
sample:
  mov r0,r8
  mov r1,r9
  movs r2,#64
  movs r3,#0
tap:
  ldr r4,[r0],#-4
  ldr r5,[r1],#4
  mla r3,r4,r5,r3
  subs r2,#1
  bne tap
  ubfx r4,r3,#15,#1
  add r3,r12
  add r3,r4
  ssat r3,#16,r3,asr #15
  str r3,[r10],#4
  add.w r8,r8,#4
  subs r7,#1
  bne sample
  subs.w r11,r11,#1
  bne block
  wfi
@ K6 only. The hardware frame saves the flags, r6 counts exceptions.
event:
  adds r6,#1
  bx lr
