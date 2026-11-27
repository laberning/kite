#pragma once

/// @file scan.h
/// @brief The idle scan of spec §3.1 `rx_scan`: cycling through a frequency list on a dwell timer,
/// never away from an arriving frame, and staying on a frequency for a hold after each frame.
/// @ingroup kite_core

#include "core/codec/messages.h"
#include "core/timer_queue.h"
#include "hal/platform_hal.h"

#include <cstdint>

namespace kite::core {

/// Most frequencies of an `rx_scan` (spec §3.1).
static constexpr uint8_t SCAN_FREQS_MAX = 16;
/// Shortest `rx_scan` dwell, in µs (spec §3.1).
static constexpr uint16_t SCAN_DWELL_MIN_US = 200;

/// @brief The schedule of one radio's `rx_scan`.
///
/// A scan holds a copy of the command's list (the command's buffer does not outlive the call), and
/// runs it on one timer of the TimerQueue. The next hop falls due at the later of the dwell
/// deadline (`dwell_us` after the last hop) and the end of the hold (`hold_us` after the last
/// frame ended). A hop that falls due while a frame is arriving waits for it: the frame's end
/// starts a new hold, so a train of frames keeps the radio on its frequency. A hop that falls due
/// while a signal reading is being taken waits for the reading (spec §3.1 `rx_scan`): the dwell is
/// extended once, until on_reading_done(), and the scan then goes on with the next frequency of the
/// list, whose dwell is a full one.
///
/// The scan does not touch the radio itself. The owner supplies a Listener, tunes the chip when
/// told to hop, and reports the frame ends that start a hold (`rx_frame`, or `rx_abort` not caused by a
/// `tx`; `tx`, `rx_on` and `idle` end the scan altogether).
///
/// Runs in the main loop's critical section and in the timer's interrupt; not thread-safe.
class Scan {
 public:
  /// What the scan needs to know of, and do to, the radio it belongs to.
  class Listener {
   public:
    virtual ~Listener() = default;
    /// True while a frame is arriving on the radio: a hop then waits (spec §3.1).
    [[nodiscard]] virtual bool frame_arriving() const = 0;
    /// True while a signal reading is being taken on the frequency the scan is on: a hop then waits
    /// for it (spec §3.1), and the owner calls on_reading_done() when it arrives.
    [[nodiscard]] virtual bool reading_open() const = 0;
    /// Moves the receiver to @p freq_hz; called only when no frame is arriving and no reading is open.
    virtual void scan_hop(uint32_t freq_hz) = 0;
  };

  /// A scan whose timer runs on @p timers, reading time from @p platform and reporting to @p listener.
  Scan(TimerQueue &timers, hal::PlatformHal &platform, Listener &listener);

  /// Remembers @p command's list, dwell and hold; a running scan ends first. The command is valid
  /// (spec §3.1 limits hold).
  void configure(const codec::RxScan &command);

  /// Starts the configured scan on its first frequency, which the caller tunes to.
  /// @return that frequency in Hz.
  uint32_t begin();

  /// Ends the scan and cancels its timer; does nothing when not running.
  void end();

  /// True between begin() and end().
  [[nodiscard]] bool running() const { return running_; }
  /// The frequency the scan is on, in Hz; meaningful while running().
  [[nodiscard]] uint32_t current_hz() const { return freqs_[index_]; }

  /// A frame on the current frequency ended or aborted (not because of a `tx`): starts, or restarts,
  /// the hold, and lets a hop that waited for the frame go on. Call only while running().
  void on_frame_end();

  /// The reading that held a hop has arrived: the hop goes on now, unless a frame began meanwhile (its
  /// end lets the hop go on, on_frame_end()). Does nothing when no hop was held or the scan is not running.
  void on_reading_done();

 private:
  /// The timer fired: hop unless a frame is arriving.
  void on_timer_();
  /// The timer's callback.
  static void timer_thunk(void *self);

  TimerQueue &timers_;                ///< Owns the timer's place in the due order.
  hal::PlatformHal &platform_;        ///< The clock.
  Listener &listener_;                ///< The radio.
  TimerQueue::Timer timer_;           ///< Fires when the next hop is due.
  uint32_t freqs_[SCAN_FREQS_MAX]{};  ///< The list, in Hz.
  uint8_t count_{0};                  ///< Entries in @ref freqs_, 1..16.
  uint8_t index_{0};                  ///< The entry the scan is on.
  uint16_t dwell_us_{0};              ///< Time per frequency, in µs, at least 200.
  uint16_t hold_us_{0};               ///< Stay after a frame ends, in µs; 0 = no hold.
  uint32_t due_us_{0};                ///< When the next hop falls due, on the `t_us` clock.
  bool running_{false};               ///< Between begin() and end().
  bool hop_held_{false};              ///< A hop fell due while a reading was open and waits for it.
};

}  // namespace kite::core
