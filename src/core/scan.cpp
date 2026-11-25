/// @file scan.cpp
/// @brief The idle scan (see the header).
/// @ingroup kite_core

#include "core/scan.h"

#include "core/time.h"

#include <cassert>

namespace kite::core {

Scan::Scan(TimerQueue &timers, hal::PlatformHal &platform, Listener &listener)
    : timers_(timers), platform_(platform), listener_(listener), timer_(&Scan::timer_thunk, this) {}

void Scan::configure(const codec::RxScan &command) {
  assert(command.num_freqs >= 1 && command.num_freqs <= SCAN_FREQS_MAX && command.dwell_us >= SCAN_DWELL_MIN_US);
  end();
  count_ = command.num_freqs;
  for (uint8_t i = 0; i < count_; i++)
    freqs_[i] = command.freq(i);
  dwell_us_ = command.dwell_us;
  hold_us_ = command.hold_us;
}

uint32_t Scan::begin() {
  assert(count_ > 0);
  running_ = true;
  hop_held_ = false;
  index_ = 0;
  due_us_ = platform_.now_us() + dwell_us_;
  timers_.arm(timer_, due_us_);
  return freqs_[0];
}

void Scan::end() {
  running_ = false;
  hop_held_ = false;
  timers_.cancel(timer_);
}

void Scan::on_frame_end() {
  assert(running_);
  if (hold_us_ != 0) {
    const uint32_t hold_end_us = platform_.now_us() + hold_us_;
    if (is_before(due_us_, hold_end_us))
      due_us_ = hold_end_us;  // each frame restarts the hold
  }
  timers_.arm(timer_, due_us_);  // also when the timer had fired during the frame and lies idle
}

void Scan::on_reading_done() {
  if (!running_ || !hop_held_)
    return;
  hop_held_ = false;
  on_timer_();  // the dwell was extended by the reading's time, once; the next one is a full dwell again
}

void Scan::timer_thunk(void *self) { static_cast<Scan *>(self)->on_timer_(); }

void Scan::on_timer_() {
  if (!running_)
    return;
  if (listener_.frame_arriving()) {
    return;  // the frame's end re-arms the timer: it starts a hold, or lets this hop go on
  }
  if (listener_.reading_open()) {
    // Retuning now would restart the receiver and the reading with it, so a dwell shorter than the receiver's
    // settle would never yield one: the hop waits for the reading, and on_reading_done() lets it go on.
    hop_held_ = true;
    return;
  }
  hop_held_ = false;
  index_ = static_cast<uint8_t>((index_ + 1U) % count_);
  due_us_ = platform_.now_us() + dwell_us_;
  timers_.arm(timer_, due_us_);
  listener_.scan_hop(freqs_[index_]);
}

}  // namespace kite::core
