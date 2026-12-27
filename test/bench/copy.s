@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
pass:
  mov r0,r8
  mov r1,r9
  mov.w r2,#4096
word:
  ldr r4,[r0],#4
  str r4,[r1],#4
  add r3,r4
  subs r2,#1
  bne word
  subs r7,#1
  bne pass
  wfi
