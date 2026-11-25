#pragma once

/// @file longest_span.h
/// @brief The longest of many time spans and what ran in it: the measurement behind a development build's interrupt
/// handler durations.
/// @ingroup kite_core

#include "core/time.h"

#include <cstdint>

namespace kite::core {

/// @brief Keeps the longest span seen, and a caller-chosen identifier of what ran in it.
///
/// A development build measures a handler by reading the `t_us` clock at its entry and exit and handing both to
/// record(); the identifier is whatever names the work cheaply (a function address, a bit set of the events served).
/// The class does no clock reads itself, so it is the same on the host, where the tests run it, and on the chip.
class LongestSpan {
 public:
  /// Records the span from @p entry_us to @p exit_us (both on the `t_us` clock, the exit at or after the entry,
  /// correct across the wrap) that ran @p what. A span that equals the longest so far keeps the first one's @p what.
  /// The first span is always kept, also when it is shorter than the clock's tick (a handler can run in under 1 µs,
  /// and then `max_us()` is 0 and `what()` still names it); runs() says that any span was recorded at all.
  void record(TimeUs entry_us, TimeUs exit_us, uintptr_t what) {
    const uint32_t span_us = elapsed_us(entry_us, exit_us);
    if (runs_ == 0 || span_us > max_us_) {
      max_us_ = span_us;
      what_ = what;
    }
    runs_++;
  }

  /// The longest span so far, in µs; 0 before the first record().
  [[nodiscard]] uint32_t max_us() const { return max_us_; }
  /// The identifier recorded with the longest span.
  [[nodiscard]] uintptr_t what() const { return what_; }
  /// How many spans were recorded (wraps after 2^32): 0 means the measured code never ran, which a longest span of 0 µs
  /// cannot tell from code that ran in less than a tick.
  [[nodiscard]] uint32_t runs() const { return runs_; }

 private:
  uint32_t max_us_{0};  ///< The longest span so far, in µs.
  uintptr_t what_{0};   ///< What ran in it, as the caller named it.
  uint32_t runs_{0};    ///< Spans recorded, see runs().
};

}  // namespace kite::core
