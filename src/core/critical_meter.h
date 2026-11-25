#pragma once

/// @file critical_meter.h
/// @brief The longest critical section and where it began and ended: the measurement behind a development build's
/// `critical max` report, with a way to leave a named section out of it.
/// @ingroup kite_core

#include "core/time.h"

#include <cstdint>

namespace kite::core {

/// @brief Keeps the longest outermost critical section (ADR 0005) and the code addresses that took and left it.
///
/// A development build's platform calls enter() when the outermost section begins and exit() when it ends, with the
/// `t_us` clock and the caller's address. The class reads no clock, so it is the same on the host, where the tests
/// run it, and on the chip.
///
/// **Leaving a section out.** The development report takes critical sections itself, to copy the measurements and to
/// send its log lines; without exclude_next() the longest section it measured would be the reporter. A caller that
/// calls exclude_next() just before it enters a section has that one section left out; the request is used up by the
/// next enter(), so it never reaches a later section.
class CriticalMeter {
 public:
  /// The next enter() starts a section that exit() does not record.
  void exclude_next() { exclude_next_ = true; }

  /// The outermost section begins at @p now_us, entered by the code at @p caller.
  void enter(TimeUs now_us, uintptr_t caller) {
    entry_us_ = now_us;
    entry_caller_ = caller;
    excluded_ = exclude_next_;
    exclude_next_ = false;
  }

  /// The outermost section ends at @p now_us, left by the code at @p caller. A section left out by exclude_next() is
  /// not recorded.
  void exit(TimeUs now_us, uintptr_t caller) {
    if (excluded_)
      return;
    const uint32_t held_us = elapsed_us(entry_us_, now_us);
    if (held_us > max_us_) {
      max_us_ = held_us;
      max_entry_ = entry_caller_;
      max_exit_ = caller;
    }
  }

  /// The longest section so far, in µs; 0 before the first recorded one.
  [[nodiscard]] uint32_t max_us() const { return max_us_; }
  /// The code that entered the longest section.
  [[nodiscard]] uintptr_t max_entry() const { return max_entry_; }
  /// The code that left the longest section.
  [[nodiscard]] uintptr_t max_exit() const { return max_exit_; }

 private:
  TimeUs entry_us_{0};         ///< When the outermost section running now began, on the `t_us` clock.
  uintptr_t entry_caller_{0};  ///< Who entered it.
  bool exclude_next_{false};   ///< See exclude_next().
  bool excluded_{false};       ///< The section running now is left out of the measurement.
  uint32_t max_us_{0};         ///< The longest recorded section so far, in µs.
  uintptr_t max_entry_{0};     ///< Who entered the longest section so far.
  uintptr_t max_exit_{0};      ///< Who left it.
};

}  // namespace kite::core
