#pragma once

/// @file platform.h
/// @brief The nRF52840 `PlatformHal`: the `t_us` clock, the single alarm, the reset services, the
/// critical section and the reset services.
/// @ingroup kite_ports

#include "core/critical_meter.h"
#include "core/longest_span.h"
#include "hal/platform_hal.h"

#include <cstdint>

namespace kite::ports::nrf52840 {

/// @brief The nRF52840 platform.
///
/// Which peripherals and interrupt levels Kite uses is tabled in `peripherals.h`.
///
/// **Clock.** TIMER3 counts at 1 MHz (16 MHz / 2^4) in 32 bits and wraps at 2^32 µs, as the HAL
/// requires. now_us() latches the counter into `CC[0]` and reads it back.
///
/// **Alarm.** One compare channel (`CC[1]`) and its interrupt. A compare fires when the counter
/// equals the value, so an alarm that is already due, or closer than ALARM_MIN_AHEAD_US to arm
/// reliably, is run by pending the interrupt instead; the handler then runs it the same way.
///
/// **Critical section.** enter_critical() raises `BASEPRI` to FreeRTOS's level (so no task switch and
/// no USB or UART interrupt can interrupt the section: its length is CPU time, not the time of
/// whatever else wants to run) and disables the RADIO and TIMER3 interrupts, which sit above that
/// level, in the NVIC. The token holds what to restore, so sections nest, and an interrupt that fires
/// meanwhile runs when the section ends.
///
/// **Reset.** The core's `init()` clears `RESETREAS` before `setup()`, so the cause comes from
/// `readResetReason()`, which holds what `init()` read.
///
/// **No watchdog.** The chip's watchdog keeps running into the bootloader, which does not feed it, so a
/// board that ran it could not be updated (serial DFU, `enter_bootloader`): see ADR 0006.
class Nrf52840Platform final : public hal::PlatformHal {
 public:
  /// The least distance in µs the alarm can be armed ahead of now; a nearer alarm is pended.
  static constexpr uint32_t ALARM_MIN_AHEAD_US = 3;

  /// Touches no peripheral until begin(): globals are constructed before the Adafruit core's
  /// `init()` has run, and `init()` is what captures and clears `RESETREAS`.
  Nrf52840Platform() = default;

  /// Takes the reset cause, then starts TIMER3 and its interrupt. Call once from `setup()`.
  void begin();

  uint32_t now_us() override;
  uint32_t uptime_ms() override;
  void call_at(uint32_t at_us, hal::AlarmFn fn, void *context) override;
  void cancel_call() override;
  bridle::ResetCause reset_cause() override { return reset_cause_; }
  void soft_reset() override;

  /// Reboots into the Adafruit UF2 bootloader through the core's `enterUf2Dfu()`, which sets
  /// `GPREGRET` to the bootloader's magic and resets.
  void enter_bootloader() override;

  /// Leaves the loader's request in `GPREGRET2` (models::nrf52840::LOADER_REQUEST_GPREGRET2) and resets.
  void enter_loader() override;
  uint32_t enter_critical() override;
  void exit_critical(uint32_t token) override;

  /// The TIMER3 interrupt handler's body: runs the alarm if it is armed.
  static void on_timer_interrupt();

#ifdef KITE_DEV
  /// The longest critical section so far, in µs, from enter_critical() to its exit_critical(),
  /// outermost sections only (development builds measure it; the budget is 100 µs, ADR 0005). The
  /// two clock reads add about 1 µs to what is measured.
  [[nodiscard]] uint32_t longest_critical_us() const { return critical_.max_us(); }
  /// Where the longest section was entered: the return address of the enter_critical() call, which
  /// `addr2line -e firmware.elf` maps to the code that took the section.
  [[nodiscard]] uint32_t longest_critical_entry() const { return static_cast<uint32_t>(critical_.max_entry()); }
  /// Where the longest section was left, as longest_critical_entry() for the exit_critical() call.
  [[nodiscard]] uint32_t longest_critical_exit() const { return static_cast<uint32_t>(critical_.max_exit()); }
  /// Leaves the next outermost critical section out of that measurement: the development report calls it before the
  /// sections it takes itself, so its own copies and log lines are not what the report names as the longest.
  void exclude_next_critical_from_measurement() { critical_.exclude_next(); }
  /// The longest run of the TIMER3 handler so far, from its entry to its exit (the timer queue's whole pass, the
  /// callbacks of the due timers included), in µs; `what()` is the alarm callback it ran. Development builds measure
  /// it with two clock reads per run. The handler is never preempted by the RADIO handler (same priority), so the
  /// span is the handler's own.
  [[nodiscard]] static const core::LongestSpan &longest_timer3() { return timer3_span_; }
#endif

 private:
  bridle::ResetCause reset_cause_{
      bridle::ResetCause::POWER_ON};  ///< From the core's captured RESETREAS, set by begin().
#ifdef KITE_DEV
  core::CriticalMeter critical_;          ///< The longest outermost critical section so far, see longest_critical_us().
  static core::LongestSpan timer3_span_;  ///< The longest TIMER3 handler run, see longest_timer3().
#endif
};

}  // namespace kite::ports::nrf52840
