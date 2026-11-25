#pragma once

/// @file report_schedule.h
/// @brief When a development build's periodic report goes out: a period after the reader started listening, and then
/// whenever a period has passed and a value changed.
/// @ingroup kite_core

#include "core/time.h"

#include <cstdint>

namespace kite::core {

/// @brief Decides when a report that only a listening reader receives is due.
///
/// A development build reports its measurements in `log` events, which reach the host only while it has `log` enabled.
/// The first report after the host enables `log` waits a whole period and is then sent whatever the values are: a
/// host that enables `log` and goes on configuring the radio (the bench tools do) takes the replies to those commands
/// and drops the events in between, so a report sent at once would reach no one, and a bench that enables `log` after
/// a run, without a reset, would see nothing when nothing changed since a report it never read. After that first one
/// a report goes out when a period has passed since the last and a value has changed. While the reader does not listen
/// no report is due, so none counts as made unseen.
///
/// The class reads no clock, so it is the same on the host, where the tests run it, and on the chip.
class ReportSchedule {
 public:
  /// A schedule with @p period_us between two reports, in µs.
  explicit constexpr ReportSchedule(uint32_t period_us) : period_us_(period_us) {}

  /// True when a report is due at @p now_us (the `t_us` clock), given whether the reader listens now
  /// (@p listening) and, asked only once a period has passed, whether a value changed since the last report
  /// (@p changed, a callable returning bool, so its reads cost nothing on the passes in between). A true return counts
  /// as the report made.
  template<typename Changed> bool due(bool listening, TimeUs now_us, Changed &&changed) {
    if (!listening) {
      listening_ = false;
      return false;
    }
    if (!listening_) {  // the reader starts listening: its first report comes a period later, whatever it says
      listening_ = true;
      first_ = true;
      since_us_ = now_us;
      return false;
    }
    if (elapsed_us(since_us_, now_us) < period_us_ || !(first_ || changed()))
      return false;
    first_ = false;
    since_us_ = now_us;
    return true;
  }

 private:
  uint32_t period_us_;     ///< Least time between two reports, and from the start of listening to the first, in µs.
  TimeUs since_us_{0};     ///< When the last report went out or the reader started listening, on the `t_us` clock.
  bool listening_{false};  ///< The reader listened on the last call.
  bool first_{false};      ///< No report has gone out since the reader started listening.
};

}  // namespace kite::core
