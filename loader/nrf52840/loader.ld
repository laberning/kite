/* Linker script of the loader. It owns the first KITE_LOADER_SIZE bytes of the application area, from the SoftDevice's
   end: the symbols come from loader/layout.h through scripts/pio_layout.py (--defsym), like the application's script
   (boards/nrf52840_app.ld), so the two never disagree. The loader has no writable data, so RAM is the stack only. */

ENTRY(loader_reset_handler)

/* memcpy and memset of the C library are all that the compiler's calls need. */
GROUP(-lgcc -lc -lnosys)

MEMORY
{
  FLASH (rx) : ORIGIN = KITE_LOADER_ORIGIN, LENGTH = KITE_LOADER_SIZE
  RAM (rwx)  : ORIGIN = 0x20006000, LENGTH = 0x20040000 - 0x20006000
}

SECTIONS
{
  .text :
  {
    KEEP(*(.isr_vector))
    *(.text*)
    *(.rodata*)
  } > FLASH

  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.eh_frame*) *(.comment) }

  /* No C runtime copies or clears anything: a global would be silently wrong, so it is a link error. */
  .data : { *(.data*) } > RAM
  .bss  : { *(.bss*) *(COMMON) } > RAM
  ASSERT(SIZEOF(.data) + SIZEOF(.bss) == 0, "the loader has no startup code for globals")
}
