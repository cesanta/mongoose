ENTRY(Reset_Handler);

MEMORY {
  flash(rx) : ORIGIN = 0x10000000, LENGTH = 4M
  sram(rwx) : ORIGIN = 0x28000000, LENGTH = 4M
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
