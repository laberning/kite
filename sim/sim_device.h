#pragma once

/// @file sim_device.h
/// @brief One simulated co-processor: the core on the simulated clock, platform, links, air and
/// radio, restarted the way the hardware restarts.
/// @ingroup kite_sim

#include "core/kite_core.h"
#include "loader/loader.h"
#include "loader/loader_core.h"
#include "sim/sim_air.h"
#include "sim/sim_clock.h"
#include "sim/sim_flash.h"
#include "sim/sim_link.h"
#include "sim/sim_platform.h"
#include "sim/sim_gfsk_radio.h"
#include "sim/sim_radio.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

namespace kite::sim {

/// @brief The whole simulated device.
///
/// It owns the simulated world (clock, air, platform, two links, an 802.15.4 radio as radio 0 and a
/// `gfsk_raw` radio as radio 1, the dual-band board of spec vector `ready_dual_band`, and the flash
/// that holds the loader's state and the application) and, while it runs, one KiteCore wired to it
/// as `main.cpp` wires the firmware. After every event of the clock it runs one pass of the core's
/// main loop, as the hardware runs it continuously between interrupts; a soft reset, a bootloader
/// request or a loader request the core made is then carried out. A reset discards the core and builds a
/// new one on the same world, so what is on the air, the clock, the flash and the counters of the
/// device's history survive it, and the core starts from nothing.
///
/// **The loader** (spec §3.3). Every boot starts with the loader's start rule (loader::decide_start()): a device
/// with a valid application starts it, unless the application asked for the loader with `enter_loader`; one without
/// starts the loader, which serves the update messages on link 0 (the UART; the board's loader has no USB). The
/// loader is the real one, loader::Loader over the flash model, so an update that fails or loses power at any
/// erase or write (flash().inject_fault()) ends as it would on a board. The simulated application is the same
/// core whatever image was stored (a test image is not a program): it reports the firmware version the stored image's
/// header named, as a real image would.
///
/// Not thread-safe. Nothing here waits: time moves only through clock().
class SimDevice {
 public:
  /// Links the device has: the UART and the USB CDC-ACM port of the firmware.
  static constexpr size_t LINKS = 2;

  /// A device that has just been powered up. Its loader serves link 0, the UART, and not link 1, the USB port, as the
  /// board's does. With @p loader_serves_uart false it serves neither: the application states `loader_link` 0 on both
  /// links and refuses `enter_loader` on both, so a host on link 0 meets what a host on the USB port of a board meets.
  explicit SimDevice(bool loader_serves_uart = true);

  /// The simulated time.
  [[nodiscard]] SimClock &clock() { return clock_; }
  /// The air the radios are on.
  [[nodiscard]] SimAir &air() { return air_; }
  /// Host link @p index (0..LINKS-1).
  [[nodiscard]] SimLink &link(size_t index) { return links_[index]; }
  /// The running core, or nullptr while the device sits in its bootloader or its loader.
  [[nodiscard]] core::KiteCore *core() { return core_.get(); }
  /// True after `enter_bootloader`, until the next reset: nothing answers.
  [[nodiscard]] bool in_bootloader() const { return in_bootloader_; }
  /// True while the loader runs (spec §3.3) instead of the application: it answers `hello` and the update messages
  /// on link 0.
  [[nodiscard]] bool in_loader() const { return loader_ != nullptr; }
  /// The flash of the loader's state and the application, for a test that makes it fail.
  [[nodiscard]] SimFlash &flash() { return flash_; }
  /// The firmware version the application reports: that of the image the loader stored last (or, before any update, the
  /// simulator's own).
  [[nodiscard]] const std::string &application_version() const { return app_version_; }

  /// How many times the device has booted, the power-up included: a host that reads the links watches it
  /// to resynchronise, as a real one does after a reset that cut a frame short.
  [[nodiscard]] uint32_t boots() const { return boots_; }

  /// Pulses the reset line: the device boots with reset cause `pin`.
  void reset_pin() { boot(bridle::ResetCause::PIN); }

  /// The power goes and comes back: the flash is powered again (what a loss in the middle of an erase or a write left
  /// in it stays) and the device boots with reset cause `power_on`.
  void power_cycle() {
    flash_.power_up();
    boot(bridle::ResetCause::POWER_ON);
  }

  /// The core's main loop at the current time: passes until one neither takes in a byte from a link
  /// nor writes one (the hardware loop spins continuously, so a backlog of commands is worked off
  /// between two interrupts), each followed by any reset or bootloader request the core made. Call it
  /// after putting bytes on a link.
  void poll();

  /// Makes the clock stop after the first event that leaves output on a link (see SimClock::stop()),
  /// or not.
  void stop_on_output(bool stop) { stop_on_output_ = stop; }

 private:
  /// Restarts the device on the current world with @p cause: the loader's start rule picks the loader or the
  /// application.
  void boot(bridle::ResetCause cause);
  /// Starts the application: a core wired as `main.cpp` wires the firmware, reporting the stored image's version.
  void start_application_(bridle::ResetCause cause);
  /// Starts the loader (links, flash, start rule's other half): it announces itself with its boot `ready` on link 0.
  void start_loader_(bridle::ResetCause cause);
  /// Puts a valid application, the simulator's own, into a flash that holds none: the state of a board that was
  /// flashed with loader and firmware together.
  void provision_application_();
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
  SimFlash flash_;                                             ///< The loader's state page and the application area.
  std::string app_version_;                                    ///< What the application reports as `fw_version`.
  std::unique_ptr<core::KiteCore> core_;           ///< The running core; null in the bootloader and the loader.
  std::optional<loader::LoaderCore> loader_core_;  ///< The loader's logic while it runs.
  std::unique_ptr<loader::Loader> loader_;         ///< The loader on link 0 while it runs.
  bool in_bootloader_{false};                      ///< See in_bootloader().
  bool loader_requested_{false};                   ///< The application asked for the loader (`enter_loader`).
  bool stop_on_output_{false};                     ///< See stop_on_output().
  uint32_t boots_{0};                              ///< See boots().
};

}  // namespace kite::sim
