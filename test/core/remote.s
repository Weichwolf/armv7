@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
@ A soft compilation-unit cut would otherwise split this small loop.
.rept 254
  nop
.endr
again:
  bl check
  subs r4,#1
  bne again
  wfi
.rept 128
  nop
.endr
check:
  ldr r2,[r0]
  cbz r2,empty
  adds r3,r2
empty:
  bx lr
