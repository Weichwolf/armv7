@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
@ Four separate services, one nested call and two short exit paths.
@ R0 is a running checksum, R1 counts work, R2 holds the remaining turns.
services:
  bl sample
  bl count
  bl mix
  bl advance
  subs r2,#1
  bne services
  wfi

@ Put the callees in separate compilation units without needing a linker.
.macro separate
  .rept 128
    nop
  .endr
.endm
separate
sample:
  ldr r3,[r4]
  eor r0,r3
  tst r3,#7
  bne sampled
  adds r1,#3
sampled:
  bx lr

separate
count:
  push {r4,r5,r6,r7,lr}
  mov r7,r1
  bl parity
  cbz r5,done
  adds r7,#1
  mov r1,r7
done:
  pop {r4,r5,r6,r7,pc}

separate
parity:
  and r5,r3,#1
  bx lr

separate
mix:
  ror r0,r0,#13
  add r0,r1
  bx lr

separate
advance:
  adds r3,#1
  str r3,[r4]
  bx lr
