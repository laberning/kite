#pragma once

/// @file layout.h
/// @brief The flash layout of a board that runs the loader: where the loader, its state page and the application
/// sit, for each SoftDevice variant. Fixed for ever once released (Kite ADR 0017).
/// @ingroup kite_loader
///
/// Flash, from the application start the bootloader jumps to (the end of the SoftDevice):
///
/// | Area | Starts at | Size |
/// |---|---|---|
/// | Loader | the SoftDevice's end | `kLoaderReserve` |
/// | State page | behind the loader's reserve | `kStateSize` |
/// | Application | behind the state page | to `kFlashEnd` |
///
/// The numbers are plain constants of this header and nothing else: the loader's code, the host tests and the
/// build read them here. The build reads them with `scripts/layout_header.py` (the one reader of this file) and gives
/// them to the linker as symbols (`scripts/pio_layout.py`), so the linker scripts carry no address, and the loader's
/// and the application's images cannot disagree about where the other one lies.

#include "flash.h"

#include <cstdint>

namespace kite::loader {

// === The numbers ===

/// Where the loader starts on a board with SoftDevice S140 6.1.1 (ItsyBitsy and Feather): the application start of
/// the Adafruit bootloader, the first byte behind the SoftDevice. The bootloader jumps here, so the loader's vector
/// table sits here.
static constexpr uint32_t kS140V6LoaderOrigin = 0x26000;
/// Where the application starts on S140 6.1.1: behind the loader's reserve and the state page.
static constexpr uint32_t kS140V6AppOrigin = 0x2F000;
/// Where the loader starts on a board with SoftDevice S140 7.3.0 (both XIAO boards): one page further, because that
/// SoftDevice is one page larger.
static constexpr uint32_t kS140V7LoaderOrigin = 0x27000;
/// Where the application starts on S140 7.3.0.
static constexpr uint32_t kS140V7AppOrigin = 0x30000;
/// Flash reserved for the loader's code (bytes), on both variants; the loader never grows past it. The loader measures
/// well below half of it (`make loader-size`); 32 KB is the rule's answer for a loader of at most 16 KB (ADR 0017).
static constexpr uint32_t kLoaderReserve = 0x8000;
/// The loader's state page (bytes): one flash page, right behind the loader's reserve.
static constexpr uint32_t kStateSize = 0x1000;
/// One past the last flash byte an application may use, on all four boards: the end of the FLASH region of the Adafruit
/// core's application linker scripts. The 28 KB behind it, up to the bootloader at `0xF4000`, is the core's user data
/// area (its internal file system), which Kite does not use and the loader never writes.
static constexpr uint32_t kFlashEnd = 0xED000;

/// Start of the nRF52840's SRAM (nRF52840 product specification, memory map). The SoftDevice keeps the first 24 KB
/// (`0x20000000` to `0x20006000`, which the application's linker script leaves out); the loader uses none of it.
static constexpr uint32_t kRamStart = 0x20000000;
/// One past the last byte of the nRF52840's SRAM (256 KB): the loader's initial stack pointer.
static constexpr uint32_t kRamEnd = 0x20040000;

// === The layout of one variant ===

/// @brief The areas of one SoftDevice variant.
struct Layout {
  uint32_t loader_origin{0};  ///< First byte of the loader: the bootloader's start address for the application.
  uint32_t app_origin{0};     ///< First byte of the application, page aligned: its vector table sits here.

  /// First byte of the state page: right behind the loader's reserve.
  [[nodiscard]] constexpr uint32_t state_origin() const { return loader_origin + kLoaderReserve; }
  /// Flash available to the application (bytes): the longest image it may be, a whole number of pages.
  [[nodiscard]] constexpr uint32_t app_bytes() const { return kFlashEnd - app_origin; }

  /// True when the areas follow each other without gap or overlap, every one starts on a page, and the application
  /// has at least a page: the loader, then its state page, then the application, all below `kFlashEnd`.
  [[nodiscard]] constexpr bool valid() const {
    return loader_origin % kPageBytes == 0 && kLoaderReserve % kPageBytes == 0 && kStateSize == kPageBytes &&
           app_origin == state_origin() + kStateSize && app_origin < kFlashEnd && app_bytes() % kPageBytes == 0;
  }

  /// The data areas as the loader's logic takes them (flash.h).
  [[nodiscard]] constexpr FlashLayout flash_layout() const {
    return FlashLayout{state_origin(), app_origin, app_bytes()};
  }
};

/// The layout on S140 6.1.1.
static constexpr Layout kS140V6{kS140V6LoaderOrigin, kS140V6AppOrigin};
/// The layout on S140 7.3.0.
static constexpr Layout kS140V7{kS140V7LoaderOrigin, kS140V7AppOrigin};

static_assert(kS140V6.valid(), "the S140 6.1.1 layout has a gap, an overlap or an unaligned area");
static_assert(kS140V7.valid(), "the S140 7.3.0 layout has a gap, an overlap or an unaligned area");
static_assert(kS140V6.flash_layout().valid() && kS140V7.flash_layout().valid(),
              "a layout the loader's logic would refuse");

}  // namespace kite::loader
