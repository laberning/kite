/// @file sim_clock.cpp
/// @brief Lockstep simulated time (see the header).
/// @ingroup kite_sim

#include "sim/sim_clock.h"

#include <algorithm>

namespace kite::sim {

SimClock::EventId SimClock::at(uint64_t t_us, Action action) {
  const EventId id = next_id_++;
  const uint64_t due = std::max(t_us, now_us_);
  events_.emplace(std::make_pair(due, id), std::move(action));
  due_.emplace(id, due);
  return id;
}

bool SimClock::cancel(EventId id) {
  const auto due = due_.find(id);
  if (due == due_.end())
    return false;
  events_.erase(std::make_pair(due->second, id));
  due_.erase(due);
  return true;
}

void SimClock::advance_to(uint64_t t_us) {
  stop_requested_ = false;
  while (!stop_requested_ && !events_.empty() && events_.begin()->first.first <= t_us) {
    const auto first = events_.begin();
    const auto [due, id] = first->first;
    Action action = std::move(first->second);
    events_.erase(first);
    due_.erase(id);
    now_us_ = std::max(now_us_, due);
    action();
    if (after_event_)
      after_event_();
  }
  if (!stop_requested_)
    now_us_ = std::max(now_us_, t_us);
  stop_requested_ = false;
}

}  // namespace kite::sim
