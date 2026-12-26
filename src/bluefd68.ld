SECTIONS {
  . = 0x8000;
  .text : { *bluefd68_start.o(.text) *(.text .text.*) *(.rodata .rodata.*) *(.data .data.*) . = ALIGN(2); }
  .bss : { __bss_start = .; *(.bss .bss.* COMMON) . = ALIGN(4); __bss_end = .; }
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
