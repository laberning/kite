#pragma once

/// @file handover.h
/// @brief Starting the application that is linked behind the loader.
/// @ingroup kite_loader
///
/// Provisional: the loader's only job so far is this hand-over, the feasibility test of the update loader. It
/// reproduces what the Adafruit bootloader does before it starts an application (`bootloader_app_start`), one level
/// further: the bootloader starts the loader the same way, so the loader is the "bootloader" of the application.
///
/// Interrupts: the CPU's vector table base (`SCB->VTOR`) stays `0`, where the MBR's table is. The MBR forwards every
/// interrupt to the SoftDevice (the bootloader started it with `SD_MBR_COMMAND_INIT_SD`), and the SoftDevice forwards
/// them to the table whose address `sd_softdevice_vector_table_base_set()` last stored. The bootloader stored the
/// loader's address; the loader stores the application's. The application, which never sets `VTOR` either (the Adafruit
/// core does not), then runs exactly as if the bootloader had started it, including its SoftDevice calls
/// (`sd_softdevice_is_enabled()` in `yield()`), which a `VTOR` pointing at the application's own table would break.

#include <cstdint>

namespace kite::loader {

/// The first two words of an application image, which is its vector table (ARMv7-M: initial stack pointer, then the
/// reset handler).
struct ApplicationHeader {
  uint32_t initial_sp = 0;     ///< Initial main stack pointer: inside RAM, word aligned.
  uint32_t reset_handler = 0;  ///< Address of the reset handler, Thumb bit (bit 0) set, inside the application area.
};

/// Whether @p header describes a startable application: the stack pointer lies in RAM and is word aligned, and the
/// reset handler is a Thumb address inside the application's flash area. An erased page (`0xFFFFFFFF`) never passes.
/// The Adafruit bootloader applies the same test to an image whose settings carry no CRC.
bool is_startable(const ApplicationHeader &header);

/// The application header at `kAppOrigin`, read from flash.
ApplicationHeader read_application_header();

/// Disables and clears every NVIC interrupt, points the SoftDevice's forwarding at the application's vector table,
/// loads its stack pointer and jumps to its reset handler. Never returns. When the application does not pass
/// is_startable(), or the SoftDevice refuses the vector table, the loader stays here (nothing here can report it yet).
[[noreturn]] void start_application();

}  // namespace kite::loader
