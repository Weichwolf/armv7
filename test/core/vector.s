@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
  cpsid i
  cpsie i
  movs r0,#0
  it eq
  moveq r1,#42
  wfi
  adds r1,#1
  wfi
irq:
  movs r0,#7
  adds r4,#1
  bx lr
