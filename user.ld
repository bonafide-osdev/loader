/* The loader: a flat image (made from the ELF file), with the header the
   kernel reads (header.s) at its start */
OUTPUT_ARCH(i386)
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
  .data           :
  {
    /* C++ constructors and destructors, which libc's startup code runs (as in
       lib's elf.ld) */
    __CTOR_LIST__ = .; LONG((__CTOR_END__ - __CTOR_LIST__) / 4 - 2) *(.init_array*) *(.ctors*) LONG(0) __CTOR_END__ = .;
    __DTOR_LIST__ = .; LONG((__DTOR_END__ - __DTOR_LIST__) / 4 - 2) *(.fini_array*) *(.dtors*) LONG(0) __DTOR_END__ = .;
    *(.data*)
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
