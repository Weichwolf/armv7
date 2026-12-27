@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
.fpu fpv4-sp-d16
@ Read LR before the BLX replaces it with the return address.
adr.w lr,compute
orr lr,lr,#1
blx lr
wfi
.balign 4
compute:
  movs r0,#41
  vmls.f32 s0,s1,s2
  vnmla.f32 s3,s1,s2
  vnmls.f32 s4,s5,s2
  vmrs r1,fpscr
  bx lr
