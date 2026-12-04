#pragma once

/// @file handover.h
/// @brief Starting the application that is linked behind the loader.
/// @ingroup kite_loader
///
/// It reproduces what the Adafruit bootloader does before it starts an application (`bootloader_app_start`), one level
/// further: the bootloader starts the loader the same way, so the loader is the "bootloader" of the application.
///
/// Interrupts: the CPU's vector table base (`SCB->VTOR`) stays `0`, where the MBR's table is. The MBR forwards every
/// interrupt to the SoftDevice (the bootloader started it with `SD_MBR_COMMAND_INIT_SD`), and the SoftDevice forwards
/// them to the table whose address `sd_softdevice_vector_table_base_set()` last stored. The bootloader stored the
/// loader's address; the loader stores the application's. The application, which never sets `VTOR` either (the Adafruit
/// core does not), then runs exactly as if the bootloader had started it, including its SoftDevice calls
/// (`sd_softdevice_is_enabled()` in `yield()`), which a `VTOR` pointing at the application's own table would break.

#include "app_image.h"
#include "layout.h"

namespace kite::loader {

/// The application header at the application start of @p layout, read from flash.
[[nodiscard]] ApplicationHeader read_application_header(const Layout &layout);

/// Disables and clears every NVIC interrupt, points the SoftDevice's forwarding at the application's vector table,
/// loads its stack pointer and jumps to its reset handler. The caller has checked is_startable(), and has stopped
/// everything the loader started that writes to RAM (the UART's DMA). Returns only when the SoftDevice refuses the
/// vector table: the forwarding still points at the loader, and the caller stays in loader mode instead of starting
/// an application whose interrupts would reach the loader's table. A reset would not help, because the next boot
/// would try the same hand-over again.
void start_application(const Layout &layout);

/// Disables and un-pends every interrupt, so nothing left armed reaches a vector table that is not ready for it.
void quiesce_interrupts();

}  // namespace kite::loader
