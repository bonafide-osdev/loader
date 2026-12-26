/* The loader: a flat image (made from the ELF file), with the header the
   kernel reads (header.s) at its start */
ENTRY(_start)

SECTIONS
{
  PROVIDE (__executable_start = 0x8000000); . = 0x8000000;
  .text           :
  {
    *(.text*)
  }
  .rodata         : {
    *(.rodata*)
  }
  /* (nothing can write to the pages before this) */
  . = ALIGN(0x1000);
  _data_start = .;
  .data           :
  {
    /* C++ constructors and destructors, which libc's startup code runs (as in
       lib's elf.ld) */
    . = ALIGN(8);
    __CTOR_LIST__ = .; *(.init_array*) *(.ctors*) __CTOR_END__ = .;
    __DTOR_LIST__ = .; *(.fini_array*) *(.dtors*) __DTOR_END__ = .;
    *(.data*)
    /* (libc's position independent. Before edata, as start.s clears what's after it) */
    *(.got.plt*)
    *(.got*)
  }
  _edata = .; PROVIDE (edata = .);
  . = ALIGN(0x20000);
  __bss_start = .;
  .bss            :
  {
   *(.bss*)
   *(COMMON)
  }
  . = ALIGN(0x20000);
  _end = .; PROVIDE (end = .);
  /DISCARD/ : { *(.eh_frame) *(.comment) *(.note*) }
}
