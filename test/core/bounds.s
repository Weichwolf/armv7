@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
@ Test both partial and whole-loop grants, reverse stride and a final
@ partial instruction deadline. r0 is a count of bytes, not words.
next:
  ldr r3,[r1],#-4
  str r3,[r2],#4
  adds r4,r4,r3
  subs r0,#4
  bne next
  it eq
  moveq r7,#53
  wfi
