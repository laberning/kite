/* Linker script of an application that sits behind the loader (provisional), on an nRF52840 with SoftDevice
   S140 7.x. It is boards/nrf52840_s140_v7.ld with one change: the application starts at KITE_APP_ORIGIN (platformio.ini
   [handover], passed as --defsym) instead of at the end of the SoftDevice, because the loader and its state page sit
   there. The flash end (0xED000, where the Adafruit bootloader begins) and RAM are the same. */

SEARCH_DIR(.)
GROUP(-lgcc -lc -lnosys)

MEMORY
{
  FLASH (rx)     : ORIGIN = KITE_APP_ORIGIN, LENGTH = 0xED000 - KITE_APP_ORIGIN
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
