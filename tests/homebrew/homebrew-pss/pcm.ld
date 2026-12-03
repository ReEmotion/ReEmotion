OUTPUT_FORMAT("elf32-littlemips")
OUTPUT_ARCH(mips)
ENTRY(_start)
SECTIONS {
  . = 0;
  .text : { *(.text) *(.text.*) }
  .rodata : { *(.rodata*) }
  . = ALIGN(16);
  _text_size = .;
  .data : { *(.data*) }
  .iopmod : { *(.iopmod) }
  . = ALIGN(16);
  _data_size = . - _text_size;
  _bss_start = .;
  .bss : { *(.bss*) *(COMMON) }
  _bss_size = . - _bss_start;
  /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.gnu.attributes) }
}
