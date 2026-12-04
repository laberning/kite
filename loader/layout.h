#pragma once

/// @file layout.h
/// @brief The flash layout the loader and the application behind it share (provisional: the sizes are
///        provisional until the loader's measured size decides them).
/// @ingroup kite_loader
///
/// Every value arrives from `platformio.ini` (`[handover]`) as a `-D` flag, and the same numbers reach the linker as
/// `--defsym`s, so the loader's code, the loader's linker script and the application's linker script
/// (`boards/nrf52840_s140_v7_behind_loader.ld`) cannot disagree.
///
/// Flash, from the application start the bootloader jumps to (the end of the SoftDevice, `0x27000` for S140 7.3.0
/// on the XIAO nRF52840):
///
/// | Area | Starts at | Size |
/// |---|---|---|
/// | Loader | `kLoaderOrigin` | `kLoaderSize` |
/// | Loader state page | `kLoaderOrigin + kLoaderSize` | `kStateSize` |
/// | Application | `kAppOrigin` | to the bootloader |

#include <cstdint>

#if !defined(KITE_LOADER_ORIGIN) || !defined(KITE_LOADER_SIZE) || !defined(KITE_STATE_SIZE) || !defined(KITE_APP_ORIGIN)
#error \
    "the layout comes from platformio.ini [handover] (KITE_LOADER_ORIGIN, KITE_LOADER_SIZE, KITE_STATE_SIZE, KITE_APP_ORIGIN)"
#endif

namespace kite::loader {

/// First byte of the loader: where the bootloader jumps to, so its vector table sits here.
static constexpr uint32_t kLoaderOrigin = KITE_LOADER_ORIGIN;
/// Flash reserved for the loader's code (bytes); the loader never grows past it.
static constexpr uint32_t kLoaderSize = KITE_LOADER_SIZE;
/// The loader's state page (bytes), one flash page, behind the loader's area.
static constexpr uint32_t kStateSize = KITE_STATE_SIZE;
/// First byte of the application: its vector table (initial stack pointer, then the reset handler) sits here.
static constexpr uint32_t kAppOrigin = KITE_APP_ORIGIN;

static_assert(kAppOrigin == kLoaderOrigin + kLoaderSize + kStateSize,
              "the application starts right behind the loader's area and its state page");

/// Start of the nRF52840's SRAM (nRF52840 product specification, memory map). The SoftDevice keeps the first 24 KB
/// (`0x20000000` to `0x20006000`, which the application's linker script leaves out); the loader uses none of it.
static constexpr uint32_t kRamStart = 0x20000000;
/// One past the last byte of the nRF52840's SRAM (256 KB): the loader's initial stack pointer.
static constexpr uint32_t kRamEnd = 0x20040000;
/// One past the last flash byte an application may use: the bootloader starts here on the XIAO (the first byte of
/// the Adafruit bootloader's region, `boards/nrf52840_s140_v7.ld`: FLASH ends at `0xED000`).
static constexpr uint32_t kFlashEnd = 0xED000;

}  // namespace kite::loader
