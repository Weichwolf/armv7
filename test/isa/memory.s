@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
str r1,[r0,#1]
ldrsb.w r2,[r0,#4]
ldrsh.w r3,[r0,#3]
ldrh r4,[r0,#2]
strd r1,r2,[r0,#8]!
ldrd r5,r6,[r0],#8
stmdb r0!,{r1-r4}
ldm r0!,{r7-r10}
ldrex r11,[r0]
strex r12,r1,[r0]
strex r11,r2,[r0]
str r12,[r0,#4]
ldrexb r2,[r0]
clrex
strexb r3,r4,[r0]
ldrexh r4,[r0]
strexh r5,r7,[r0]
wfi
