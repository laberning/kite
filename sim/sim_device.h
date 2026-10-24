#pragma once

/// @file sim_device.h
/// @brief One simulated co-processor: the core on the simulated clock, platform, links, air and
/// radio, restarted the way the hardware restarts.
/// @ingroup kite_sim

#include "core/kite_core.h"
#include "sim/sim_air.h"
#include "sim/sim_clock.h"
#include "sim/sim_link.h"
#include "sim/sim_platform.h"
#include "sim/sim_gfsk_radio.h"
#include "sim/sim_radio.h"

#include <cstddef>
#include <memory>

namespace kite::sim {

/// @brief The whole simulated device.
///
/// It owns the simulated world (clock, air, platform, two links, an 802.15.4 radio as radio 0 and a
/// `gfsk_raw` radio as radio 1, the dual-band board of spec vector `ready_dual_band`) and, while it
/// runs, one KiteCore wired to it as `main.cpp` wires the firmware. After every event of the clock
/// it runs one pass of the core's main loop, as the hardware runs it continuously between
/// interrupts; a soft reset or a bootloader request the core made is then carried out. A reset
/// discards the core and builds a new one on the same world, so what is on the air, the clock and
/// the counters of the device's history survive it, and the core starts from nothing.
///
/// Not thread-safe. Nothing here waits: time moves only through clock().
class SimDevice {
 public:
  /// Links the device has: the UART and the USB CDC-ACM port of the firmware.
  static constexpr size_t LINKS = 2;

  /// A device that has just been powered up.
  SimDevice();

  /// The simulated time.
  [[nodiscard]] SimClock &clock() { return clock_; }
  /// The air the radios are on.
  [[nodiscard]] SimAir &air() { return air_; }
  /// Host link @p index (0..LINKS-1).
  [[nodiscard]] SimLink &link(size_t index) { return links_[index]; }
  /// The running core, or nullptr while the device sits in its bootloader.
  [[nodiscard]] core::KiteCore *core() { return core_.get(); }
  /// True after `enter_bootloader`, until the next reset: nothing answers.
  [[nodiscard]] bool in_bootloader() const { return core_ == nullptr; }

  /// How many times the device has booted, the power-up included: a host that reads the links watches it
  /// to resynchronise, as a real one does after a reset that cut a frame short.
  [[nodiscard]] uint32_t boots() const { return boots_; }

  /// Pulses the reset line: the device boots with reset cause `pin`.
  void reset_pin() { boot(bridle::ResetCause::PIN); }

  /// The core's main loop at the current time: passes until one neither takes in a byte from a link
  /// nor writes one (the hardware loop spins continuously, so a backlog of commands is worked off
  /// between two interrupts), each followed by any reset or bootloader request the core made. Call it
  /// after putting bytes on a link.
  void poll();

  /// Makes the clock stop after the first event that leaves output on a link (see SimClock::stop()),
  /// or not.
  void stop_on_output(bool stop) { stop_on_output_ = stop; }

 private:
  /// Restarts the core on the current world with @p cause.
  void boot(bridle::ResetCause cause);
  /// True when any link holds output the host has not taken.
  [[nodiscard]] bool has_output() const;
  /// Changes whenever the core reads or writes a byte on any link.
  [[nodiscard]] uint64_t progress() const;

  SimClock clock_;                                             ///< Time and events.
  SimAir air_{clock_};                                         ///< The air.
  SimPlatform platform_{clock_};                               ///< Clock and reset services for the core.
  SimLink links_[LINKS] = {SimLink(clock_), SimLink(clock_)};  ///< The host links.
  SimRadio radio_{clock_, air_, 0};                            ///< Radio 0, the 802.15.4 one, on the air as source 0.
  SimGfskRadio gfsk_radio_{clock_, air_, 1};                   ///< Radio 1, the gfsk_raw one, as source 1.
  std::unique_ptr<core::KiteCore> core_;                       ///< The running core; null in the bootloader.
  bool stop_on_output_{false};                                 ///< See stop_on_output().
  uint32_t boots_{0};                                          ///< See boots().
};

}  // namespace kite::sim
