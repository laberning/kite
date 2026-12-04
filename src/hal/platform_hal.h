#pragma once

/// @file platform_hal.h
/// @brief The chip's clock, alarm, reset and interrupt-masking services as the core uses them.
/// @ingroup kite_hal

#include "bridle_protocol.h"

#include <cstdint>

namespace kite::hal {

/// A function called when the alarm expires; @p context is the pointer given to PlatformHal::call_at.
using AlarmFn = void (*)(void *context);

/// @brief Time and system services.
///
/// The `t_us` clock is a free-running 32-bit counter at 1 MHz shared by all radios (spec §2.2);
/// it wraps after about 71.6 minutes, so compare readings only through `core/time.h`.
class PlatformHal {
 public:
  virtual ~PlatformHal() = default;

  /// The `t_us` clock now.
  virtual uint32_t now_us() = 0;

  /// Milliseconds since boot, for `stats.uptime_ms`. Wraps after about 49.7 days.
  virtual uint32_t uptime_ms() = 0;

  /// Calls @p fn(@p context) once, when the `t_us` clock reaches @p at_us (immediately if it has
  /// already). There is a single alarm: a new call replaces the previous one. @p fn runs in
  /// interrupt context on the nRF52840, so it only touches state the core protects.
  virtual void call_at(uint32_t at_us, AlarmFn fn, void *context) = 0;

  /// Cancels the pending alarm, if any.
  virtual void cancel_call() = 0;

  /// Why the co-processor last reset (`ready`'s `reset_cause`).
  virtual bridle::ResetCause reset_cause() = 0;

  /// Reboots the co-processor. On hardware this does not return.
  virtual void soft_reset() = 0;

  /// Reboots into the bootloader. On hardware this does not return.
  virtual void enter_bootloader() = 0;

  /// Reboots into the loader (spec §3.3): the port keeps the request across the reboot, where the loader reads it
  /// (the nRF52840: a retained register), and the stored application stays valid. On hardware this does not return.
  virtual void enter_loader() = 0;

  /// Masks the interrupts that call into the core (radio and alarm) and returns the state to
  /// restore. Calls nest: pass each returned token to exit_critical() in reverse order.
  virtual uint32_t enter_critical() = 0;

  /// Restores the interrupt state saved by the matching enter_critical().
  virtual void exit_critical(uint32_t token) = 0;
};

}  // namespace kite::hal
