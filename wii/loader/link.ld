ENTRY(_start)
SECTIONS {
  . = 0x80004000;
  .text : { *(.text.start) *(.text*) }
  . = ALIGN(32);
  .rodata : { *(.rodata*) *(.sdata2*) }
  . = ALIGN(32);
  .data : { *(.data*) *(.sdata*) }
  . = ALIGN(32);
  __bss_start = .;
  .bss : { *(.sbss*) *(.bss*) *(COMMON) }
  . = ALIGN(32);
  __bss_end = .;
  . = . + 0x10000;
  __stack_top = .;
  ASSERT(. < 0x803F0000, "runtime too large")
  . = 0x80400000;
  .menuimg : { KEEP(*(.menuimg)) }
  /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}
