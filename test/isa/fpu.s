@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
.fpu fpv4-sp-d16
vmsr fpscr,r0
vmov.f32 s0,#1.5
vmov.f32 s1,#-2.0
vadd.f32 s2,s0,s1
vmul.f32 s3,s2,s1
vfma.f32 s3,s1,s1
vsqrt.f32 s4,s3
vneg.f32 s5,s4
vcvt.s32.f32 s6,s5
vcvt.f32.s32 s7,s6
vcmp.f32 s3,s0
vmrs APSR_nzcv,fpscr
it gt
movgt r3,#23
vmov s8,r1
vcvtb.f16.f32 s9,s8
vcvtt.f16.f32 s9,s0
vcvtb.f32.f16 s10,s9
vcvtt.f32.f16 s11,s9
vpush {d0-d5}
vpop {d8-d13}
vdiv.f32 s12,s0,s13
vmrs r4,fpscr
wfi
