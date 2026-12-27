@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
dispatch:
  ldr.w r4,[r8,r0,lsl #2]
  blx r4
  subs r2,#1
  bne dispatch
  wfi
common:
  eor.w r1,r1,r0,ror #1
  adds r1,#3
  bx lr
@ Eight 20-byte handlers at offset 20.
.irp number,1,2,3,4,5,6,7,8
  push {lr}
  add r1,r0
  eor.w r1,r1,#\number
  adds r0,#3
  and.w r0,r0,#7
  bl common
  pop {pc}
.endr
