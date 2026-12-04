#pragma once

/// @file nvmc_flash.h
/// @brief The loader's flash on the nRF52840: page erase and word writes through the NVMC.
/// @ingroup kite_loader

#include "flash.h"
#include "flash_window.h"

#include <cstddef>
#include <cstdint>

namespace kite::loader {

/// @brief A Flash over the NVMC, confined to a FlashWindow.
///
/// Only the state page and the application area can be erased or written; an address outside them, or an unaligned
/// one, is refused with `false` before the NVMC is touched, so the loader's own code, the SoftDevice and the
/// bootloader cannot be reached through it. Every operation is checked by reading the flash back: an erase that left a
/// byte other than `kErasedByte`, or a word that does not read as written, is a failure (`false`), which the logic
/// above turns into `error(flash_fail)`. The CPU stalls while the NVMC erases or writes, because the loader runs from
/// the same flash; a page erase takes up to 85 ms and a word write about 41 µs (nRF52840 product specification, NVMC).
/// The SoftDevice is not enabled, so the NVMC is the loader's to use directly. The instruction cache is off after
/// reset and nothing in the loader or the Adafruit bootloader turns it on, so a read sees what the NVMC wrote.
class NvmcFlash final : public Flash {
 public:
  /// A flash that accepts the state page and the application area of @p layout.
  explicit NvmcFlash(const FlashLayout &layout) : window_(layout) {}

  bool erase_page(uint32_t address) override;
  bool write_words(uint32_t address, const uint8_t *data, size_t length) override;
  [[nodiscard]] const uint8_t *read(uint32_t address) const override;

 private:
  FlashWindow window_;  ///< What may be erased and written.
};

}  // namespace kite::loader
