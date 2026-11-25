#pragma once

/// @file uart_timing.h
/// @brief How long one character occupies an asynchronous serial line, from the baud rate and the frame format.
/// @ingroup kite_core

#include <cstdint>

namespace kite::core {

/// The format of one UART character: the bits that follow the start bit.
struct UartFrameFormat {
  uint32_t data_bits;    ///< Data bits per character (5 to 9).
  uint32_t parity_bits;  ///< 1 when the format has a parity bit, else 0.
  uint32_t stop_bits;    ///< Stop bits per character (1 or 2).
};

/// 8N1, the format of the Bridle UART binding (spec §2.1): 8 data bits, no parity, one stop bit.
static constexpr UartFrameFormat UART_8N1{8, 0, 1};

/// Bits one character puts on the line, the start bit included: 10 for 8N1.
constexpr uint32_t uart_bits_per_char(const UartFrameFormat &format) {
  return 1U + format.data_bits + format.parity_bits + format.stop_bits;
}

/// The time one whole character, up to the end of its last stop bit, takes at @p baud, in µs, rounded up so a wait
/// of this length never ends before the stop bit has left. 0 when @p baud is 0.
constexpr uint32_t uart_char_time_us(uint32_t baud, const UartFrameFormat &format = UART_8N1) {
  if (baud == 0)
    return 0;
  const uint64_t bit_us_times_baud = static_cast<uint64_t>(uart_bits_per_char(format)) * 1000000U;
  return static_cast<uint32_t>((bit_us_times_baud + baud - 1U) / baud);
}

}  // namespace kite::core
