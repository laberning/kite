/* Linker script of the loader (provisional). The loader owns the first `KITE_LOADER_SIZE` bytes of the
   application area; the addresses come from platformio.ini [handover] as --defsym, like the application's script
   (boards/nrf52840_s140_v7_behind_loader.ld). The loader has no writable data, so RAM is the stack only. */

ENTRY(loader_reset_handler)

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
