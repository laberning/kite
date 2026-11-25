/// @file timer_queue.cpp
/// @brief Logical timers on one alarm (see the header).
/// @ingroup kite_core

#include "core/timer_queue.h"

#include "core/time.h"

namespace kite::core {

void TimerQueue::unlink_(Timer &timer) {
  Timer **link = &head_;
  while (*link != nullptr && *link != &timer)
    link = &(*link)->next_;
  if (*link != nullptr)
    *link = timer.next_;
  timer.next_ = nullptr;
  timer.armed_ = false;
}

void TimerQueue::arm(Timer &timer, uint32_t due_us) {
  if (timer.armed_)
    unlink_(timer);
  timer.due_us_ = due_us;
  // Insert after every timer due at or before this one, so equal deadlines keep arming order.
  Timer **link = &head_;
  while (*link != nullptr && !is_before(due_us, (*link)->due_us_))
    link = &(*link)->next_;
  timer.next_ = *link;
  *link = &timer;
  timer.armed_ = true;
  if (!running_)
    program_alarm_();
}

void TimerQueue::cancel(Timer &timer) {
  if (!timer.armed_)
    return;
  unlink_(timer);
  if (!running_)
    program_alarm_();
}

void TimerQueue::clear() {
  while (head_ != nullptr)
    unlink_(*head_);
  if (!running_)
    program_alarm_();
}

void TimerQueue::program_alarm_() {
  if (head_ == nullptr) {
    platform_.cancel_call();
  } else {
    platform_.call_at(head_->due_us_, &TimerQueue::on_alarm, this);
  }
}

void TimerQueue::on_alarm(void *self) { static_cast<TimerQueue *>(self)->run_due_(); }

void TimerQueue::run_due_() {
  running_ = true;
  while (head_ != nullptr && is_at_or_after(platform_.now_us(), head_->due_us_)) {
    Timer &timer = *head_;
    unlink_(timer);
#ifdef KITE_DEV
    const uint32_t entry_us = platform_.now_us();
    timer.fn_(timer.context_);
    longest_callback_.record(entry_us, platform_.now_us(), reinterpret_cast<uintptr_t>(timer.fn_));
#else
    timer.fn_(timer.context_);
#endif
  }
  running_ = false;
  program_alarm_();
}

}  // namespace kite::core
