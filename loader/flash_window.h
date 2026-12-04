#pragma once

/// @file flash_window.h
/// @brief The part of flash the loader may erase and write: its state page and the application area, nothing else.
/// @ingroup kite_loader

#include "flash.h"

#include <cstddef>
#include <cstdint>

namespace kite::loader {

/// @brief The addresses a flash driver accepts: from the state page to the end of the application area.
///
/// The loader's own code, the SoftDevice and the bootloader lie outside it, so a wrong address from the logic above (a
/// bug, or an image whose length the layout did not bound) is refused by the driver instead of erasing code that can
/// never be replaced over the link. Erases are page aligned and writes word aligned, as the hardware needs.
class FlashWindow {
 public:
  /// The window that covers the state page and the application area of @p layout.
  explicit constexpr FlashWindow(const FlashLayout &layout)
      : first_(layout.state_origin), end_(layout.app_origin + layout.app_bytes) {}

  /// True when the page at @p address may be erased: page aligned and inside the window.
  [[nodiscard]] constexpr bool allows_erase(uint32_t address) const {
    return address % kPageBytes == 0 && address >= first_ && address < end_;
  }

  /// True when @p length bytes at @p address may be written: word aligned, not empty, and all inside the window.
  [[nodiscard]] constexpr bool allows_write(uint32_t address, size_t length) const {
    return address % kWordBytes == 0 && length % kWordBytes == 0 && length != 0 && address >= first_ &&
           address < end_ && length <= end_ - address;
  }

 private:
  uint32_t first_;  ///< The first byte of the window: the state page.
  uint32_t end_;    ///< One past the last byte of the window: the end of the application area.
};

}  // namespace kite::loader
