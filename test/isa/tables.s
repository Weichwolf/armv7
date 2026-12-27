@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
@ The two tables are readable gaps in the declared code image.
tbb [pc, r0]
.byte 1, 3
movs r2,#0
b next
movs r2,#1
nop
.balign 4
next:
tbh [pc,r1,lsl #1]
.hword 2,4
movs r3,#0
wfi
movs r3,#1
wfi
