/* Linker script of the application on an nRF52840 with SoftDevice S140 6.x or 7.x, behind the loader. The Adafruit
   core's own scripts start the application at the end of the SoftDevice (0x26000 on S140 6.1.1, 0x27000 on 7.3.0); here
   the loader and its state page sit there, so the application starts at KITE_APP_ORIGIN and ends where the Adafruit
   bootloader begins, KITE_FLASH_END. Both come from loader/layout.h through scripts/pio_layout.py (--defsym), the one
   place the layout is written down, so this one script serves both SoftDevice variants. RAM and the rest match the
   core's scripts, whose common part is included below. */

SEARCH_DIR(.)
GROUP(-lgcc -lc -lnosys)

MEMORY
{
  FLASH (rx)     : ORIGIN = KITE_APP_ORIGIN, LENGTH = KITE_FLASH_END - KITE_APP_ORIGIN
  RAM (rwx) :  ORIGIN = 0x20006000, LENGTH = 0x20040000 - 0x20006000
}

SECTIONS
{
  . = ALIGN(4);
  .svc_data :
  {
    PROVIDE(__start_svc_data = .);
    KEEP(*(.svc_data))
    PROVIDE(__stop_svc_data = .);
  } > RAM

  .fs_data :
  {
    PROVIDE(__start_fs_data = .);
    KEEP(*(.fs_data))
    PROVIDE(__stop_fs_data = .);
  } > RAM
} INSERT AFTER .data;

INCLUDE "nrf52_common.ld"
