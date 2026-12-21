/* An engine module for the board (doc/engines.md "Engine modules"): non-PIC Cortex-M7 code
 * linked at 0, executed in place from wherever it is put after the loader adds that address to
 * every place that holds one: an R_ARM_ABS32 word, or a Thumb-2 MOVW/MOVT pair (LLVM's, the Rust
 * engines'), which awva's packager awva-package lists (nsc/package.h).
 * Read-only only: a module has no writable static data and no constructors. */
ENTRY(nsc_entry)

/* Linked at 0. The room a slot gives an image (src/synth/module_host.hpp kSlotImage) is checked by
 * the packager's next step (awva-package module --limits module_host.hpp), in the same build
 * command: an image over it fails its build, not its install. */
SECTIONS
{
  . = 0;
  .text :
  {
    KEEP(*(.text.nsc_entry))
    *(.text*)
    . = ALIGN(4);
  }

  .rodata :
  {
    *(.rodata*)
    . = ALIGN(4);
  }

  /* everything the image must not have: checked below, so a module that needs one fails to link */
  .data : { *(.data*) }
  .bss : { *(.bss*) *(COMMON) }
  .init_array : { *(.init_array*) *(.preinit_array*) *(.ctors*) }
  .fini_array : { *(.fini_array*) *(.dtors*) }
  .got : { *(.got*) }

  /* unwind tables: no exceptions in a module, and nothing reads them */
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.ARM.attributes.discard) }

  __image_end = .;
}

ASSERT(SIZEOF(.data) == 0, "an engine module has no .data (writable statics): make it constant")
ASSERT(SIZEOF(.bss) == 0, "an engine module has no .bss (writable statics, guard variables): make it constant")
ASSERT(SIZEOF(.init_array) == 0, "an engine module has no static constructors (.init_array)")
ASSERT(SIZEOF(.fini_array) == 0, "an engine module has no static destructors (.fini_array)")
ASSERT(SIZEOF(.got) == 0, "an engine module is not position-independent code (.got)")
