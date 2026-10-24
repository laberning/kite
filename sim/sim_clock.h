#pragma once

/// @file sim_clock.h
/// @brief The simulator's time: a 64-bit µs clock that moves only when the simulation is asked to
/// advance, running scheduled events in time order.
/// @ingroup kite_sim

#include <cstdint>
#include <functional>
#include <map>
#include <utility>

namespace kite::sim {

/// @brief Lockstep simulated time (D2: there is no realtime mode).
///
/// Everything that happens in the simulation is an event on this clock: the platform's alarm, the
/// air's frame boundaries, the radio's transmissions. advance_to() runs them in order of time, and
/// events due at the same time in the order they were scheduled, so a run is deterministic. The
/// clock is 64-bit; the core sees its low 32 bits as `t_us` (SimPlatform).
class SimClock {
 public:
  /// Identifies a scheduled event, for cancel(). Never 0.
  using EventId = uint64_t;
  /// What an event runs.
  using Action = std::function<void()>;

  /// The current time in µs since the simulation started.
  [[nodiscard]] uint64_t now_us() const { return now_us_; }

  /// Schedules @p action at @p t_us; a time in the past runs at the next advance, at the current time.
  EventId at(uint64_t t_us, Action action);

  /// Cancels an event that has not run. @return false when it already ran or was cancelled.
  bool cancel(EventId id);

  /// Runs every event due at or before @p t_us, in order, with now_us() at each event's time (or
  /// the current time, for one scheduled in the past), then sets the time to @p t_us. Events
  /// scheduled by an event run in the same call when due by then. Does nothing if @p t_us is in
  /// the past. After stop() it ends early instead, with the time at the last event that ran.
  void advance_to(uint64_t t_us);

  /// Ends the advance_to() in progress after the event that is running (and its after-event
  /// action): the simulation then stands at that event's time. Does nothing outside advance_to().
  void stop() { stop_requested_ = true; }

  /// advance_to(now_us() + @p delta_us).
  void advance(uint64_t delta_us) { advance_to(now_us_ + delta_us); }

  /// Sets a function that runs after every event, at that event's time: the simulated main loop
  /// (`KiteCore::poll()`), which on hardware runs continuously between interrupts.
  void set_after_event(Action action) { after_event_ = std::move(action); }

  /// Events waiting to run.
  [[nodiscard]] size_t pending() const { return events_.size(); }

 private:
  uint64_t now_us_{0};                                     ///< The current time, µs.
  EventId next_id_{1};                                     ///< The id of the next event scheduled.
  std::map<std::pair<uint64_t, EventId>, Action> events_;  ///< Due time and id (= arrival order) to action.
  std::map<EventId, uint64_t> due_;                        ///< Due time of each pending id, to find it in @ref events_.
  Action after_event_;                                     ///< See set_after_event().
  bool stop_requested_{false};                             ///< stop() was called during the advance in progress.
};

}  // namespace kite::sim
