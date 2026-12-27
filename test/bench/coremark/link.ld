/* SPDX-License-Identifier: GPL-3.0-only */
ENTRY(_start)
SECTIONS {
  .text 0 : { *(.start) *(.text .text.*) }
  .data 0x4000 : { *(.rodata .rodata.*) *(.data .data.*) }
  .bss (NOLOAD) : { *(.bss .bss.*) }
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
}
