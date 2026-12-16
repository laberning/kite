#pragma once

/// @file uart_timing.h
/// @brief How long one character occupies an asynchronous serial line, from the baud rate and the frame format, and the
/// idle gap a sender keeps before its first byte (spec §2.2).
/// @ingroup kite_core

#include "core/time.h"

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

/// Character times a sender holds its TX line idle after it takes the pin, before its first byte (spec §2.2): the
/// receiver's UART has then seen the idle level, so its framing is in step with the first byte.
static constexpr uint32_t TX_IDLE_CHARS = 2;

/// The idle gap of a sender at @p baud, in µs: TX_IDLE_CHARS character times. 0 when @p baud is 0.
constexpr uint32_t tx_idle_gap_us(uint32_t baud, const UartFrameFormat &format = UART_8N1) {
  return TX_IDLE_CHARS * uart_char_time_us(baud, format);
}

/// @brief The wait before a UART sender's first byte: armed when the sender takes its TX pin, open once the idle gap
/// has passed.
///
/// A link that has a TX line asks open() before it writes and accepts nothing until it says yes, so the first frame
/// after a reset, a loader's start or the hand-over from the loader to the application never begins in the pin's first
/// moments. A gate that was never armed is open. The test is wrap-safe on the 32-bit clock (core::elapsed_us()), and a
/// gate that has opened stays open until it is armed again: the elapsed time wraps after about 71.6 min, and a gate
/// that compared it on every write would close for the length of the gap once per wrap.
class TxIdleGate {
 public:
  /// Starts the wait now, for @p gap_us µs.
  void arm(TimeUs now_us, uint32_t gap_us) {
    armed_at_us_ = now_us;
    gap_us_ = gap_us;
    waiting_ = true;
  }

  /// True when the gap has passed at @p now_us, or the gate was never armed; once true, true until the next arm().
  [[nodiscard]] bool open(TimeUs now_us) {
    if (waiting_ && elapsed_us(armed_at_us_, now_us) >= gap_us_)
      waiting_ = false;
    return !waiting_;
  }

 private:
  TimeUs armed_at_us_{0};  ///< The clock reading when arm() was called, µs.
  uint32_t gap_us_{0};     ///< How long after arm() the gate opens, µs.
  bool waiting_{false};    ///< Armed and the gap has not yet been seen to pass.
};

}  // namespace kite::core
