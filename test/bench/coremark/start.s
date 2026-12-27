@ SPDX-License-Identifier: GPL-3.0-only
.syntax unified
.thumb
.section .start,"ax",%progbits
.global _start
.type _start,%function
_start:
  bl main
  wfi
.size _start,.-_start
