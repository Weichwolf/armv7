@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
@ r0=0x7fff8000, r1=0xffff0002, r2=memory
smulbb r3,r0,r1
smlatt r4,r0,r1,r3
smuad r5,r0,r1
smusdx r6,r0,r1
smulwt r7,r0,r1
smmulr r8,r0,r1
smmla r9,r0,r1,r3
smmls r10,r0,r1,r3
usad8 r11,r0,r1
uadd8 r12,r0,r1
stm r2!,{r3-r12}
sel r3,r0,r1
ssub16 r4,r0,r1
mrs r5,apsr
sasx r6,r0,r1
uhsub8 r7,r0,r1
qadd16 r8,r0,r1
uqsub16 r9,r0,r1
sxtab16 r10,r0,r1,ror #8
uxtah r11,r0,r1,ror #16
ssat16 r12,#8,r0
stm r2!,{r3-r12}
usat16 r3,#8,r0
qdsub r4,r1,r0
qadd r5,r0,r0
qsub r6,r1,r0
mrs r7,apsr
smull r8,r9,r0,r1
smlaldx r8,r9,r0,r1
umull r10,r11,r0,r1
umaal r10,r11,r0,r1
stm r2!,{r3-r11}
wfi
