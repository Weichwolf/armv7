@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
lsls.w r2,r0,r1
mrs r3,apsr
msr apsr_nzcvq,r12
lsrs.w r4,r0,r1
mrs r5,apsr
msr apsr_nzcvq,r12
asrs.w r6,r0,r1
mrs r7,apsr
msr apsr_nzcvq,r12
rors.w r8,r0,r1
mrs r9,apsr
msr apsr_nzcvq,r12
rrxs r10,r0
mrs r11,apsr
wfi
