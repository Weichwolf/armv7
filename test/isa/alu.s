@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
movw r0,#0xffff
movt r0,#0x7fff
adds r1,r0,#1
ite vs
movvs r2,#19
movvc r2,#99
subs r3,r2,#20
adcs r3,r2
rsbs r4,r3,#0
mov r5,#33
asrs r4,r5
ubfx r6,r0,#3,#12
bfi r6,r2,#16,#6
rbit r7,r2
clz r8,r2
sdiv r9,r1,r4
udiv r10,r0,r2
mov.w r11,#0x55005500
orr.w r12,r11,r11,lsr #8
wfi
