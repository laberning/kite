#pragma once

/// @file app_image.h
/// @brief What the loader checks of the application's first two words before it hands over to it.
/// @ingroup kite_loader

#include "layout.h"

#include <cstdint>
#include <cstring>

namespace kite::loader {

/// The first two words of an application image, which is its vector table (ARMv7-M: initial stack pointer, then the
/// reset handler).
struct ApplicationHeader {
  uint32_t initial_sp = 0;     ///< Initial main stack pointer: inside RAM, word aligned.
  uint32_t reset_handler = 0;  ///< Address of the reset handler, Thumb bit (bit 0) set, inside the application area.
};

/// The header of the application whose first bytes are at @p app (at least 8 readable bytes, in flash order). The chip
/// is little-endian, as is the host the tests run on.
[[nodiscard]] inline ApplicationHeader header_of(const uint8_t *app) {
  ApplicationHeader header;
  std::memcpy(&header.initial_sp, app, sizeof(header.initial_sp));
  std::memcpy(&header.reset_handler, app + sizeof(header.initial_sp), sizeof(header.reset_handler));
  return header;
}

/// Whether @p header describes an application that can start on @p layout: the stack pointer lies in RAM and is word
/// aligned, and the reset handler is a Thumb address inside the application's flash area. An erased page
/// (`0xFFFFFFFF`) never passes. The Adafruit bootloader applies the same test to an image whose settings carry no
/// CRC. The hash of a stored application says its bytes are the ones that were sent, not that they are a program
/// for this chip, so the start rule asks for both (decide_boot() in start_rule.h).
[[nodiscard]] constexpr bool is_startable(const ApplicationHeader &header, const Layout &layout) {
  constexpr uint32_t kThumbBit = 1;  // bit 0 of a branch target: the Thumb state
  const bool stack_ok = header.initial_sp > kRamStart && header.initial_sp <= kRamEnd && (header.initial_sp & 3u) == 0;
  const uint32_t handler = header.reset_handler & ~kThumbBit;
  const bool handler_ok =
      (header.reset_handler & kThumbBit) != 0 && handler >= layout.app_origin && handler < kFlashEnd;
  return stack_ok && handler_ok;
}

}  // namespace kite::loader
