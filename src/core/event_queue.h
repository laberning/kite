#pragma once

/// @file event_queue.h
/// @brief The single ordered queue of everything the co-processor tells the host (spec §6): one
/// FIFO for all radios, with room reserved for replies and a fixed rule for what is dropped when it
/// fills.
/// @ingroup kite_core

#include "bridle_protocol.h"
#include "core/codec/frame.h"
#include "core/codec/messages.h"
#include "core/stats.h"

#include <cstddef>
#include <cstdint>

namespace kite::core {

/// Slots in the queue, replies and events together.
static constexpr size_t EVENT_QUEUE_CAPACITY = 32;
/// Radios a build can carry, one transmission in flight each.
static constexpr size_t MAX_RADIOS = 2;
/// Slots only replies may take. A command is accepted only while this many are free, so its reply
/// and everything already owed always find room and no reply is ever dropped: one reply to the
/// command, and per radio one `tx_done` for a transmission in flight and one unsolicited
/// `error(radio_fault)` (a radio whose `tx_done` is still queued can fault outside a transmission).
static constexpr size_t REPLY_RESERVE = 1 + (2 * MAX_RADIOS);
/// The queue length (events and replies together) up to which an event may take a slot, reported in `ready` as
/// `event_queue_depth`: the most events the queue keeps, with no reply waiting. Beyond it only replies take slots, so
/// REPLY_RESERVE slots stay free whatever the host leaves unread (ADR 0012).
static constexpr size_t EVENT_CAPACITY = EVENT_QUEUE_CAPACITY - REPLY_RESERVE;
/// The longest body a queued event holds: an `rx_frame` with a 127-byte PSDU is 140 bytes, and a `ready` at its
/// largest (both info strings at their bound, a descriptor per radio, the queue depth and the reset cause) is 135.
static constexpr size_t MAX_EVENT_BODY = 160;
static_assert(bridle::READY_BODY_FIXED_BYTES + (2 + bridle::INFO_FW_VERSION_MAX_BYTES) +
                      (2 + bridle::INFO_BOARD_MAX_BYTES) + (MAX_RADIOS * (2 + bridle::RADIO_DESCRIPTOR_BYTES)) +
                      (2 + 1) + (2 + 1) <=
                  MAX_EVENT_BODY,
              "the largest ready must fit a queued event");
/// The longest PSDU of an IEEE 802.15.4 frame, without its FCS.
static constexpr size_t MAX_PSDU_BYTES = 127;
static_assert(bridle::RX_FRAME_BODY_FIXED_BYTES + MAX_PSDU_BYTES <= MAX_EVENT_BODY,
              "an rx_frame with a full PSDU must fit");

/// @brief One queued message, encoded except for its message counter and CRC, which are assigned
/// when it is written to the link (spec §2.2).
struct QueuedEvent {
  uint8_t msg_type{0};             ///< `bridle::MsgType`, 0x80..0xFF.
  uint8_t len{0};                  ///< Bytes used in @ref body.
  uint8_t body[MAX_EVENT_BODY]{};  ///< The encoded body (codec `encode()` of the message's struct).
};

/// @brief The queue itself.
///
/// Events are stored as encoded bodies, so the codec's `encode()` remains the only definition of a
/// layout. Slots are linked rather than shifted, which keeps dropping a queued `log` from the
/// middle O(1) in memory moves: producers run in interrupt context.
///
/// **Concurrency.** Nothing here locks. Producers in interrupts call push_event()/push_reply() as
/// they are; the main loop wraps every call in a CriticalSection (ADR 0005), so all calls are
/// serialised.
///
/// **What is dropped when it is full** (spec §6). Replies (`ready`, `params_ack`, `ack`, `tx_done`,
/// `error`, `rssi`, `stats`; the message types of `bridle::is_reply()`) use any free slot and are never dropped.
/// The invariant (ADR 0012): every accepted command has a slot for its reply and for what it owes, whatever the host
/// leaves unread. accepting_commands() takes a command only while REPLY_RESERVE slots are free, and an event takes a
/// slot only while the queue, replies included, is shorter than EVENT_CAPACITY, so the reserve stays free of events
/// however many replies wait unread. `event_queue_depth` is therefore the most events the queue keeps; with replies
/// waiting it keeps that many fewer. When no event slot is left, a `log` event is dropped (Stats::log_dropped); a
/// frame event (`rx_start`, `rx_frame`, `rx_abort`) first evicts the oldest queued `log`, and if there is none is
/// itself dropped and counted (Stats::rx_overflow) so a later `rx_overflow` can report how many. A `log` therefore
/// never takes the place of an `rx_frame`.
class EventQueue {
 public:
  /// A queue that counts its drops in @p stats.
  explicit EventQueue(Stats &stats) : stats_(stats) { clear(); }

  /// What push_event() did.
  enum class Push : uint8_t {
    QUEUED,   ///< The event is in the queue.
    DROPPED,  ///< The event was dropped and counted.
  };

  /// Queues a reply. @return false only when all slots are taken or @p len exceeds MAX_EVENT_BODY,
  /// which the reserve and the command gate make impossible; callers treat it as a bug.
  bool push_reply(uint8_t msg_type, const uint8_t *body, size_t len);

  /// Queues an event (`rx_start`, `rx_frame`, `rx_abort`, `log`), applying the drop rules above.
  Push push_event(uint8_t msg_type, const uint8_t *body, size_t len);

  /// Encodes @p fields with the codec and queues them as a reply of type @p type. @return false as
  /// push_reply() does, or when the fields do not encode.
  template<class Fields> bool reply(bridle::MsgType type, const Fields &fields) {
    uint8_t body[MAX_EVENT_BODY];
    codec::ByteWriter w(body, sizeof(body));
    return codec::encode(fields, w) && push_reply(static_cast<uint8_t>(type), body, w.size());
  }

  /// Encodes @p fields and queues them as an event of type @p type, as push_event() does.
  template<class Fields> Push event(bridle::MsgType type, const Fields &fields) {
    uint8_t body[MAX_EVENT_BODY];
    codec::ByteWriter w(body, sizeof(body));
    if (!codec::encode(fields, w))
      return Push::DROPPED;
    return push_event(static_cast<uint8_t>(type), body, w.size());
  }

  /// Removes the oldest event into @p out. @return false when the queue is empty. Also queues the
  /// pending `rx_overflow` once the removal has made room.
  bool pop(QueuedEvent &out);

  /// Events and replies queued now.
  [[nodiscard]] size_t size() const { return count_; }
  /// True while a command may be taken from the host: REPLY_RESERVE slots are free.
  [[nodiscard]] bool accepting_commands() const { return EVENT_QUEUE_CAPACITY - count_ >= REPLY_RESERVE; }
  /// Free slots.
  [[nodiscard]] size_t free_slots() const { return EVENT_QUEUE_CAPACITY - count_; }
  /// Frame events dropped since the last `rx_overflow` was queued.
  [[nodiscard]] uint32_t pending_overflow() const { return pending_overflow_; }

  /// Empties the queue (after a reboot).
  void clear();

 private:
  /// True when an event (not a reply) may take one more slot: the queue, replies included, is shorter than
  /// EVENT_CAPACITY. Replies queued by a host that reads slowly count, so they never push the slots owed to accepted
  /// commands (REPLY_RESERVE) into the events' reach, and an event that is admitted always finds a slot.
  [[nodiscard]] bool event_room_() const { return count_ < EVENT_CAPACITY; }
  /// Appends @p event's slot at the tail; the caller has checked there is a free slot.
  bool append_(uint8_t msg_type, const uint8_t *body, size_t len);
  /// Queues the pending `rx_overflow` if there is room for it.
  void flush_overflow_();
  /// Removes the oldest queued `log` event. @return false if none is queued.
  bool evict_oldest_log_();
  /// Unlinks slot @p index whose predecessor is @p prev (NONE for the head) and frees it.
  void unlink_(uint8_t index, uint8_t prev);

  static constexpr uint8_t NONE = 0xFF;  ///< End of a slot chain.

  Stats &stats_;                             ///< Where drops are counted.
  QueuedEvent slots_[EVENT_QUEUE_CAPACITY];  ///< Slot storage.
  uint8_t next_[EVENT_QUEUE_CAPACITY]{};     ///< Per slot: the next slot in its chain (queue or free list).
  uint8_t head_{NONE};                       ///< Oldest queued slot.
  uint8_t tail_{NONE};                       ///< Newest queued slot.
  uint8_t free_head_{NONE};                  ///< First free slot.
  size_t count_{0};                          ///< Slots in the queue chain, events and replies.
  uint32_t pending_overflow_{0};             ///< Frame events dropped, not yet reported.
};

}  // namespace kite::core
