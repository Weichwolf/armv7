@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
mrs r0,msp
msr psp,r1
movs r2,#2
msr control,r2
isb
mrs r3,psp
mrs r4,msp
movs r2,#64
msr basepri,r2
movs r2,#96
msr basepri_max,r2
mrs r5,basepri
movs r2,#32
msr basepri_max,r2
mrs r6,basepri
movs r2,#3
msr control,r2
isb
cpsid i
mrs r7,msp
svc #1
wfi
.balign 4
handler:
mrs r8,ipsr
mrs r9,control
mov r10,lr
bx lr
