@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
movs r3,#9
ldr r1,[r0]
adds r1,#3
str r1,[r2]
wfi
