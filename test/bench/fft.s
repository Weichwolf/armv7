@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
@ r12 counts transforms. r0, r1, r2 are reset each pass.
pass:
  mov.w r0,#0x4000
  mov.w r1,#0x8000
  movs r2,#0
reverse:
  rbit r3,r2
  lsr.w r3,r3,#24
  ldr r4,[r0,r2,lsl #2]
  str r4,[r1,r3,lsl #2]
  adds r2,#1
  cmp.w r2,#256
  bne reverse
  movs r0,#4
  mov.w r2,#512
stage:
  mov.w r1,#0x8000
group:
  add r3,r1,r0
  mov.w r4,#0x6000
  mov r5,r0
pair:
  ldr r6,[r1]
  ldr r7,[r3]
  ldr r8,[r4]
  smusd r9,r7,r8
  smuadx r10,r7,r8
  add.w r9,r9,#16384
  add.w r10,r10,#16384
  asr.w r9,r9,#15
  asr.w r10,r10,#15
  sxth r7,r6
  asr.w r8,r6,#16
  add r11,r7,r9
  add lr,r8,r10
  asr.w r11,r11,#1
  asr.w lr,lr,#1
  pkhbt r6,r11,lr,lsl #16
  str r6,[r1],#4
  sub r11,r7,r9
  sub lr,r8,r10
  asr.w r11,r11,#1
  asr.w lr,lr,#1
  pkhbt r6,r11,lr,lsl #16
  str r6,[r3],#4
  add r4,r2
  subs r5,#4
  bne pair
  mov r1,r3
  cmp.w r1,#0x8400
  bne group
  lsls r0,#1
  lsrs r2,#1
  cmp r2,#4
  bhs stage
  subs.w r12,r12,#1
  bne pass
  wfi
