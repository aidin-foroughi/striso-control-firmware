/* An engine module for the board (research/board_engine_modules.md §1.4): non-PIC Cortex-M7 code
 * linked at 0, executed in place from wherever it is put after the loader adds that address to
 * every R_ARM_ABS32 word (awva's packager awva-package lists them; -mword-relocations leaves no other kind).
 * Read-only only: a module has no writable static data and no constructors. */
ENTRY(nsc_entry)

MEMORY
{
  /* a slot's image: src/synth/module_host.hpp kSlotImage (modules.cmake checks they agree) */
  IMAGE (rx) : ORIGIN = 0x00000000, LENGTH = 43360
}

SECTIONS
{
  .text :
  {
    KEEP(*(.text.nsc_entry))
    *(.text*)
    . = ALIGN(4);
  } > IMAGE

  .rodata :
  {
    *(.rodata*)
    . = ALIGN(4);
  } > IMAGE

  /* everything the image must not have: checked below, so a module that needs one fails to link */
  .data : { *(.data*) } > IMAGE
  .bss : { *(.bss*) *(COMMON) } > IMAGE
  .init_array : { *(.init_array*) *(.preinit_array*) *(.ctors*) } > IMAGE
  .fini_array : { *(.fini_array*) *(.dtors*) } > IMAGE
  .got : { *(.got*) } > IMAGE

  /* unwind tables: no exceptions in a module, and nothing reads them */
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.ARM.attributes.discard) }

  __image_end = .;
}

ASSERT(SIZEOF(.data) == 0, "an engine module has no .data (writable statics): make it constant")
ASSERT(SIZEOF(.bss) == 0, "an engine module has no .bss (writable statics, guard variables): make it constant")
ASSERT(SIZEOF(.init_array) == 0, "an engine module has no static constructors (.init_array)")
ASSERT(SIZEOF(.fini_array) == 0, "an engine module has no static destructors (.fini_array)")
ASSERT(SIZEOF(.got) == 0, "an engine module is not position-independent code (.got)")
