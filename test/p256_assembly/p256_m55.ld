ENTRY(Reset_Handler);

MEMORY {
  flash(rx) : ORIGIN = 0x00000000, LENGTH = 512K
  sram(rwx) : ORIGIN = 0x21000000, LENGTH = 4M
}

_estack = ORIGIN(sram) + LENGTH(sram);

SECTIONS {
  .vectors : { KEEP(*(.isr_vector)) } > flash
  .text : { *(.text* .text.*) } > flash
  .rodata : { *(.rodata*) } > flash

  .data : {
    _sdata = .;
    *(.data SORT(.data.*))
    _edata = .;
  } > sram AT > flash
  _sidata = LOADADDR(.data);

  .bss : { _sbss = .; *(.bss SORT(.bss.*) COMMON) _ebss = .; } > sram

  . = ALIGN(8);
  _end = .;
  end = .;
}
