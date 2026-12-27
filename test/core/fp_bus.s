@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
.fpu fpv4-sp-d16
vmsr fpscr,r2
vdiv.f32 s2,s0,s1
ldr r1,[r0]
vcvtr.s32.f32 s3,s4
vmrs r3,fpscr
wfi
