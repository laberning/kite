#pragma once

/// @file rssi_probe.h
/// @brief The measurement of the `get_rssi` reply bound on the co-processor's own clock (spec §4, profile table): a
/// build with `KITE_RSSI_PROBE` reports, for every reading it answers, when the reply was queued and how long after
/// the main-loop passes that took the command. A build without it records nothing and reports nothing.
/// @ingroup kite_core

#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace kite::core {

/// @brief Times a `get_rssi` from the main-loop pass that took the command to the moment its reply was queued.
///
/// The spec's bound runs from the arrival of the command's last byte at the co-processor to the first byte of the
/// reply being queued. The core cannot see a byte arrive: the link hands its bytes over when the main loop reads
/// them. A command is complete only once its last byte is in, so that byte arrived after the previous pass had read
/// the link, and the time from the *start of the previous pass* to the queued reply bounds the spec's span from above.
/// The probe records both starts and the reply time, all `t_us`:
///  - `reply_us - pass_us`: from the pass that took the command to the reply (the core's and the port's own work);
///  - `reply_us - previous_pass_us`: from the pass before (the reply bound, with the wait for the main loop in it).
/// A pass is the start of one KiteCore::poll(), so the passes include whatever else the main loop does between two
/// calls (the radio ports' own poll()).
///
/// The measurement is exact for a host that sends one command and waits for its answer, as the bench script
/// (`scripts/rssi_reply.py`) does; with several commands queued in the link behind a pending reading the bytes of a
/// later command may have arrived long before the pass that took it.
///
/// The line is built in the main loop, outside the critical sections (formatting takes about 100 µs, ADR 0005),
/// after the reply is queued, so it never delays the reply it reports.
class RssiProbe {
 public:
  /// Whether this build measures. `make build KITE_RSSI_PROBE=1` sets it; a release leaves it off and the calls
  /// below are never made.
#ifdef KITE_RSSI_PROBE
  static constexpr bool ENABLED = true;
#else
  static constexpr bool ENABLED = false;
#endif

  /// Longest text a line takes, without the terminator (spec §3.2 `log` text).
  static constexpr size_t LINE_MAX = 80;

  /// A main-loop pass starts at @p now_us.
  void pass_started(uint32_t now_us) {
    previous_pass_us_ = pass_us_;
    pass_us_ = now_us;
  }

  /// The command of a reading was taken in the current pass.
  void command_taken() {
    command_pass_us_ = pass_us_;
    command_previous_pass_us_ = previous_pass_us_;
    open_ = true;
  }

  /// The reply of the open reading was queued at @p now_us.
  void reply_queued(uint32_t now_us) {
    if (!open_)
      return;
    open_ = false;
    reply_us_ = now_us;
    due_ = true;
  }

  /// The line for the reading that was answered since the last call, if any: writes it to @p out
  /// (at most LINE_MAX characters and a terminator) and returns true.
  bool take_line(char *out, size_t capacity) {
    if (!due_)
      return false;
    due_ = false;
    std::snprintf(out, capacity, "rssi t=%" PRIu32 " pass=%" PRIu32 " prev=%" PRIu32, reply_us_,
                  reply_us_ - command_pass_us_, reply_us_ - command_previous_pass_us_);
    return true;
  }

 private:
  uint32_t pass_us_{0};                   ///< Start of the current pass, on the `t_us` clock.
  uint32_t previous_pass_us_{0};          ///< Start of the pass before it.
  uint32_t command_pass_us_{0};           ///< Start of the pass that took the open reading's command.
  uint32_t command_previous_pass_us_{0};  ///< Start of the pass before that one.
  uint32_t reply_us_{0};                  ///< When the last reading's reply was queued.
  bool open_{false};                      ///< A reading was asked for and its reply is not queued yet.
  bool due_{false};                       ///< A line is waiting for take_line().
};

}  // namespace kite::core
