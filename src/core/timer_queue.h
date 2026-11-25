#pragma once

/// @file timer_queue.h
/// @brief Many logical timers (the RX end timeout, a scan's dwell and hold) multiplexed on the
/// platform's one alarm.
/// @ingroup kite_core

#include "core/longest_span.h"
#include "hal/platform_hal.h"

#include <cstdint>

namespace kite::core {

/// @brief A sorted list of due times driving a single PlatformHal alarm.
///
/// Timers are objects their users own (no allocation, no fixed slot count). Timers due in the same
/// µs run in the order they were armed. Callbacks run in the alarm's context (an interrupt on the
/// nRF52840); they may arm and cancel timers, including their own. A timer whose time has passed
/// runs at the next alarm, and all timers due by then run in one pass, so a burst of late timers
/// does not need one interrupt each.
///
/// arm() and cancel() from the main loop belong inside a critical section (ADR 0005), like every
/// other access to core state.
class TimerQueue {
 public:
  /// One logical timer. Give it its callback once; arm it as often as needed.
  class Timer {
   public:
    /// A timer that calls @p fn(@p context) when due.
    Timer(hal::AlarmFn fn, void *context) : fn_(fn), context_(context) {}
    Timer(const Timer &) = delete;
    Timer &operator=(const Timer &) = delete;
    /// True while the timer is waiting to fire.
    [[nodiscard]] bool armed() const { return armed_; }
    /// The `t_us` time it fires at; meaningful while armed().
    [[nodiscard]] uint32_t due_us() const { return due_us_; }

   private:
    friend class TimerQueue;
    hal::AlarmFn fn_;       ///< Called when due.
    void *context_;         ///< Argument of @ref fn_.
    uint32_t due_us_{0};    ///< When it fires, on the `t_us` clock.
    Timer *next_{nullptr};  ///< Next timer in due order.
    bool armed_{false};     ///< In the list.
  };

  /// A queue on @p platform's alarm.
  explicit TimerQueue(hal::PlatformHal &platform) : platform_(platform) {}

  /// Fires @p timer at @p due_us; re-arms it if it was already armed.
  void arm(Timer &timer, uint32_t due_us);
  /// Stops @p timer; does nothing if it is not armed.
  void cancel(Timer &timer);
  /// Cancels every timer (after a reboot).
  void clear();
  /// The earliest due timer, or nullptr.
  [[nodiscard]] const Timer *next() const { return head_; }

#ifdef KITE_DEV
  /// Development builds: the longest a timer's callback ran, in µs, from the clock read before it to the one after,
  /// with the callback's address as `what()`; the part of the TIMER3 handler a callback takes.
  [[nodiscard]] const LongestSpan &longest_callback() const { return longest_callback_; }
#endif

 private:
  /// Runs every timer that is due, then programs the alarm for the next.
  void run_due_();
  /// The platform's alarm callback.
  static void on_alarm(void *self);
  /// Programs (or cancels) the platform alarm for the head of the list.
  void program_alarm_();
  /// Removes @p timer from the list; it is armed.
  void unlink_(Timer &timer);

  hal::PlatformHal &platform_;  ///< Provides the clock and the one alarm.
  Timer *head_{nullptr};        ///< The earliest due timer.
  bool running_{false};         ///< run_due_() is executing: programming the alarm waits until it ends.
#ifdef KITE_DEV
  LongestSpan longest_callback_;  ///< The longest callback so far, see longest_callback().
#endif
};

}  // namespace kite::core
