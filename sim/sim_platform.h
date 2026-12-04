#pragma once

/// @file sim_platform.h
/// @brief The simulated PlatformHal: the core's clock and alarm on a SimClock, and reset requests
/// recorded for whoever runs the simulated device.
/// @ingroup kite_sim

#include "hal/platform_hal.h"
#include "sim/sim_clock.h"

#include <cstdint>

namespace kite::sim {

/// @brief PlatformHal for the host.
///
/// `now_us()` is the low 32 bits of the SimClock, so the core meets the same wrap as on hardware.
/// The single alarm is one clock event. Interrupt masking does nothing: the simulation is one
/// thread and events run only between the core's calls, so the core's critical sections have
/// nothing to exclude (ADR 0005).
///
/// `soft_reset()`, `enter_bootloader()` and `enter_loader()` do not restart anything themselves; they record the
/// request, which the owner of the simulated device takes with take_reset_request() and acts on
/// after the current event: it rebuilds the core and calls reboot().
class SimPlatform final : public hal::PlatformHal {
 public:
  /// A platform on @p clock, booted at the clock's current time.
  explicit SimPlatform(SimClock &clock) : clock_(clock), boot_us_(clock.now_us()) {}

  uint32_t now_us() override { return static_cast<uint32_t>(clock_.now_us()); }
  uint32_t uptime_ms() override { return static_cast<uint32_t>((clock_.now_us() - boot_us_) / 1000); }
  void call_at(uint32_t at_us, hal::AlarmFn fn, void *context) override;
  void cancel_call() override;
  bridle::ResetCause reset_cause() override { return reset_cause_; }
  void soft_reset() override { reset_requested_ = true; }
  void enter_bootloader() override { bootloader_requested_ = true; }
  void enter_loader() override { loader_requested_ = true; }
  uint32_t enter_critical() override { return 0; }
  void exit_critical(uint32_t /*token*/) override {}

  /// Restarts the platform as after a reset: cancels the alarm, restarts `uptime_ms()` and reports
  /// @p cause from reset_cause().
  void reboot(bridle::ResetCause cause);

  /// True once after the core called soft_reset(); the request is then cleared.
  bool take_reset_request();
  /// True once after the core called enter_bootloader(); the request is then cleared.
  bool take_bootloader_request();
  /// True once after the core called enter_loader(); the request is then cleared.
  bool take_loader_request();

 private:
  SimClock &clock_;                                               ///< Time and the alarm's event queue.
  uint64_t boot_us_;                                              ///< Clock time of the last boot, in µs.
  bridle::ResetCause reset_cause_{bridle::ResetCause::POWER_ON};  ///< What reset_cause() reports.
  SimClock::EventId alarm_{0};                                    ///< The pending alarm's event, 0 when none.
  bool reset_requested_{false};                                   ///< The core asked for a soft reset.
  bool bootloader_requested_{false};                              ///< The core asked for the bootloader.
  bool loader_requested_{false};                                  ///< The core asked for the loader.
};

}  // namespace kite::sim
