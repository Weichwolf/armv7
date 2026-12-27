@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
stmia r0!,{r2,r3}
ldmia r1!,{r4,r5}
wfi
