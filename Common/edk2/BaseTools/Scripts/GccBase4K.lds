/** @file

  Linker script for modules larger than 1 MB that require 4 KB section
  alignment. Based on GccBase.lds with COMMONPAGESIZE pinned to 0x1000.

  SPDX-License-Identifier: BSD-2-Clause-Patent

**/

SECTIONS {

  . = PECOFF_HEADER_SIZE;

  .text : ALIGN(0x1000) {
    *(.text .text.* .stub .gnu.linkonce.t.*)
    *(.rodata .rodata.* .gnu.linkonce.r.*)
    *(.got .got.*)
    *:AutoGen.obj(.data.g*Guid)
  }

  .data ALIGN(ALIGNOF(.text)) : ALIGN(0x1000) {
    *(.data .data.* .gnu.linkonce.d.*)
    *(.init_array .init_array.* .fini_array .fini_array.*)
    *(.bss .bss.*)
  }

  .eh_frame ALIGN(0x1000) : {
    KEEP (*(.eh_frame))
  }

  .rela (INFO) : {
    *(.rela .rela.*)
  }

  .hii : ALIGN(0x1000) {
    KEEP (*(.hii))
  }

  .build-id (INFO) : { *(.note.gnu.build-id) }

  /DISCARD/ : {
    *(.note.GNU-stack)
    *(.gnu_debuglink)
    *(.interp)
    *(.dynsym)
    *(.dynstr)
    *(.dynamic)
    *(.hash .gnu.hash)
    *(.comment)
  }
}
