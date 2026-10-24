/// @file event_queue.cpp
/// @brief The event queue (see the header).
/// @ingroup kite_core

#include "core/event_queue.h"

#include "bridle_enums.h"
#include "core/codec/messages.h"

#include <cstring>

namespace kite::core {

namespace {

using bridle::MsgType;

/// The largest `rx_overflow` count one message carries (its field is a u16).
constexpr uint32_t MAX_OVERFLOW_COUNT = 0xFFFF;

}  // namespace

void EventQueue::clear() {
  for (size_t i = 0; i < EVENT_QUEUE_CAPACITY; i++)
    next_[i] = i + 1 < EVENT_QUEUE_CAPACITY ? static_cast<uint8_t>(i + 1) : NONE;
  free_head_ = 0;
  head_ = tail_ = NONE;
  count_ = 0;
  events_queued_ = 0;
  pending_overflow_ = 0;
}

bool EventQueue::append_(uint8_t msg_type, const uint8_t *body, size_t len) {
  if (free_head_ == NONE || len > MAX_EVENT_BODY)
    return false;
  const uint8_t index = free_head_;
  free_head_ = next_[index];
  QueuedEvent &slot = slots_[index];
  slot.msg_type = msg_type;
  slot.len = static_cast<uint8_t>(len);
  if (len != 0)
    std::memcpy(slot.body, body, len);
  next_[index] = NONE;
  if (tail_ == NONE) {
    head_ = index;
  } else {
    next_[tail_] = index;
  }
  tail_ = index;
  count_++;
  if (!bridle::is_reply(msg_type))
    events_queued_++;
  return true;
}

bool EventQueue::push_reply(uint8_t msg_type, const uint8_t *body, size_t len) { return append_(msg_type, body, len); }

void EventQueue::flush_overflow_() {
  if (pending_overflow_ == 0 || !event_room_())
    return;
  const uint32_t reported = pending_overflow_ < MAX_OVERFLOW_COUNT ? pending_overflow_ : MAX_OVERFLOW_COUNT;
  uint8_t body[sizeof(uint16_t)];
  codec::ByteWriter w(body, sizeof(body));
  codec::encode(codec::RxOverflow{static_cast<uint16_t>(reported)}, w);
  if (append_(static_cast<uint8_t>(MsgType::RX_OVERFLOW), body, w.size()))
    pending_overflow_ -= reported;
}

void EventQueue::unlink_(uint8_t index, uint8_t prev) {
  if (prev == NONE) {
    head_ = next_[index];
  } else {
    next_[prev] = next_[index];
  }
  if (tail_ == index)
    tail_ = prev;
  if (!bridle::is_reply(slots_[index].msg_type))
    events_queued_--;
  next_[index] = free_head_;
  free_head_ = index;
  count_--;
}

bool EventQueue::evict_oldest_log_() {
  uint8_t prev = NONE;
  for (uint8_t i = head_; i != NONE; prev = i, i = next_[i]) {
    if (slots_[i].msg_type == static_cast<uint8_t>(MsgType::LOG)) {
      unlink_(i, prev);
      stats_.log_dropped++;
      return true;
    }
  }
  return false;
}

EventQueue::Push EventQueue::push_event(uint8_t msg_type, const uint8_t *body, size_t len) {
  // Report earlier drops first: the marker belongs before this event, where they happened.
  flush_overflow_();
  const bool is_log = msg_type == static_cast<uint8_t>(MsgType::LOG);
  if (!event_room_()) {
    if (is_log) {
      stats_.log_dropped++;
      return Push::DROPPED;
    }
    // A frame event makes room by sacrificing the oldest log; with none queued it is the one lost.
    if (!evict_oldest_log_()) {
      stats_.rx_overflow++;
      pending_overflow_++;
      return Push::DROPPED;
    }
  }
  return append_(msg_type, body, len) ? Push::QUEUED : Push::DROPPED;
}

bool EventQueue::pop(QueuedEvent &out) {
  if (head_ == NONE)
    return false;
  const uint8_t index = head_;
  out = slots_[index];
  unlink_(index, NONE);
  flush_overflow_();
  return true;
}

}  // namespace kite::core
