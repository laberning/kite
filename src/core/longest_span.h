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
  void record(TimeUs entry_us, TimeUs exit_us, uintptr_t what) {
    const uint32_t span_us = elapsed_us(entry_us, exit_us);
    if (span_us > max_us_) {
      max_us_ = span_us;
      what_ = what;
    }
  }

  /// The longest span so far, in µs; 0 before the first record().
  [[nodiscard]] uint32_t max_us() const { return max_us_; }
  /// The identifier recorded with the longest span.
  [[nodiscard]] uintptr_t what() const { return what_; }

 private:
  uint32_t max_us_{0};  ///< The longest span so far, in µs.
  uintptr_t what_{0};   ///< What ran in it, as the caller named it.
};

}  // namespace kite::core
