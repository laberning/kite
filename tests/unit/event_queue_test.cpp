/// @file event_queue_test.cpp
/// @brief `core/event_queue.h`: FIFO order, the reserve that keeps replies from being dropped, the
/// drop order `log` -> newest frame event, and `rx_overflow` reporting (spec §6).
/// @ingroup kite_tests

#include "core/event_queue.h"

#include "core/codec/messages.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::core;
namespace codec = kite::codec;
using ::bridle::MsgType;

constexpr uint8_t RX = static_cast<uint8_t>(MsgType::RX);
constexpr uint8_t LOG = static_cast<uint8_t>(MsgType::LOG);
constexpr uint8_t ERROR = static_cast<uint8_t>(MsgType::ERROR);
constexpr uint8_t RX_OVERFLOW = static_cast<uint8_t>(MsgType::RX_OVERFLOW);

class EventQueueTest : public ::testing::Test {
 protected:
  Stats stats;
  EventQueue queue{stats};

  /// Pushes one event whose first body byte is @p id, so order is visible when popping.
  EventQueue::Push push(uint8_t type, uint8_t id) { return queue.push_event(type, &id, 1); }

  /// Pushes @p n `rx` events with ids 0..n-1.
  void fill_rx(size_t n) {
    for (size_t i = 0; i < n; i++)
      ASSERT_EQ(push(RX, static_cast<uint8_t>(i)), EventQueue::Push::QUEUED);
  }

  /// Pops everything: the (type, first body byte) pairs in order.
  std::vector<std::pair<uint8_t, uint8_t>> drain() {
    std::vector<std::pair<uint8_t, uint8_t>> out;
    QueuedEvent e;
    while (queue.pop(e))
      out.emplace_back(e.msg_type, e.len != 0 ? e.body[0] : 0);
    return out;
  }
};

TEST_F(EventQueueTest, PopsInPushOrder) {
  push(RX, 1);
  push(LOG, 2);
  queue.push_reply(ERROR, nullptr, 0);
  push(RX, 3);
  const auto events = drain();
  ASSERT_EQ(events.size(), 4U);
  EXPECT_EQ(events[0], (std::pair<uint8_t, uint8_t>{RX, 1}));
  EXPECT_EQ(events[1], (std::pair<uint8_t, uint8_t>{LOG, 2}));
  EXPECT_EQ(events[2].first, ERROR);
  EXPECT_EQ(events[3], (std::pair<uint8_t, uint8_t>{RX, 3}));
}

TEST_F(EventQueueTest, PopFromAnEmptyQueueFails) {
  QueuedEvent e;
  EXPECT_FALSE(queue.pop(e));
}

TEST_F(EventQueueTest, SlotsAreReusedAcrossManyCycles) {
  // More pushes than slots, interleaved with pops: the free list must not leak or corrupt.
  for (int round = 0; round < 10; round++) {
    fill_rx(EVENT_CAPACITY);
    const auto events = drain();
    ASSERT_EQ(events.size(), EVENT_CAPACITY);
    for (size_t i = 0; i < events.size(); i++)
      EXPECT_EQ(events[i].second, i);
  }
  EXPECT_EQ(queue.size(), 0U);
}

TEST_F(EventQueueTest, CapacityMatchesTheAdvertisedDepth) {
  EXPECT_GE(EVENT_CAPACITY, 16U);  // the queue holds at least 16 events
  fill_rx(EVENT_CAPACITY);
  EXPECT_EQ(push(RX, 0), EventQueue::Push::DROPPED);
  EXPECT_EQ(queue.size(), EVENT_CAPACITY);
}

TEST_F(EventQueueTest, RepliesSurviveAFullQueue) {
  fill_rx(EVENT_CAPACITY);
  ASSERT_EQ(push(RX, 99), EventQueue::Push::DROPPED);
  for (size_t i = 0; i < REPLY_RESERVE; i++)
    EXPECT_TRUE(queue.push_reply(ERROR, nullptr, 0)) << "reply " << i;
  EXPECT_EQ(queue.size(), EVENT_QUEUE_CAPACITY);
  // Nothing queued was lost to make room for them.
  const auto events = drain();
  for (size_t i = 0; i < EVENT_CAPACITY; i++)
    EXPECT_EQ(events[i], (std::pair<uint8_t, uint8_t>{RX, static_cast<uint8_t>(i)}));
}

TEST_F(EventQueueTest, EventsNeverTakeTheReservedSlots) {
  fill_rx(EVENT_CAPACITY);
  EXPECT_EQ(queue.free_slots(), REPLY_RESERVE);
  EXPECT_EQ(push(LOG, 0), EventQueue::Push::DROPPED);
  EXPECT_EQ(push(RX, 0), EventQueue::Push::DROPPED);
  EXPECT_EQ(queue.free_slots(), REPLY_RESERVE);
}

TEST_F(EventQueueTest, QueuedRepliesDoNotShrinkTheAdvertisedDepth) {
  for (int i = 0; i < 5; i++)
    ASSERT_TRUE(queue.push_reply(ERROR, nullptr, 0));
  size_t queued = 0;
  while (push(RX, 0) == EventQueue::Push::QUEUED)
    queued++;
  EXPECT_EQ(queued, EVENT_CAPACITY);  // rx_queue_depth events, with five replies waiting beside them
}

TEST_F(EventQueueTest, PoppingAReplyDoesNotMakeRoomForAnEvent) {
  fill_rx(EVENT_CAPACITY);
  ASSERT_TRUE(queue.push_reply(ERROR, nullptr, 0));
  QueuedEvent out;
  ASSERT_TRUE(queue.pop(out));  // the oldest is an rx: room for one event
  EXPECT_EQ(push(RX, 99), EventQueue::Push::QUEUED);
  EXPECT_EQ(push(RX, 100), EventQueue::Push::DROPPED);
}

TEST_F(EventQueueTest, AcceptsCommandsOnlyWhileTheReserveIsFree) {
  fill_rx(EVENT_CAPACITY);
  EXPECT_TRUE(queue.accepting_commands());  // exactly REPLY_RESERVE free
  queue.push_reply(ERROR, nullptr, 0);
  EXPECT_FALSE(queue.accepting_commands());
  QueuedEvent e;
  queue.pop(e);
  EXPECT_TRUE(queue.accepting_commands());
}

TEST_F(EventQueueTest, ReplyThatCannotFitIsRefusedNotLost) {
  for (size_t i = 0; i < EVENT_QUEUE_CAPACITY; i++)
    ASSERT_TRUE(queue.push_reply(ERROR, nullptr, 0));
  EXPECT_FALSE(queue.push_reply(ERROR, nullptr, 0));
  EXPECT_EQ(queue.size(), EVENT_QUEUE_CAPACITY);
}

TEST_F(EventQueueTest, OversizeBodyIsRefused) {
  uint8_t big[MAX_EVENT_BODY + 1] = {};
  EXPECT_FALSE(queue.push_reply(ERROR, big, sizeof(big)));
  EXPECT_EQ(queue.push_event(RX, big, sizeof(big)), EventQueue::Push::DROPPED);
  EXPECT_EQ(queue.size(), 0U);
}

TEST_F(EventQueueTest, FullQueueDropsALogFirstToKeepAnRx) {
  push(RX, 0);
  push(LOG, 100);
  fill_rx(EVENT_CAPACITY - 2);  // the queue is now at its event limit
  ASSERT_EQ(queue.size(), EVENT_CAPACITY);
  EXPECT_EQ(push(RX, 200), EventQueue::Push::QUEUED);  // evicts the log
  EXPECT_EQ(stats.log_dropped, 1U);
  EXPECT_EQ(stats.rx_overflow, 0U);
  EXPECT_EQ(queue.size(), EVENT_CAPACITY);
  const auto events = drain();
  for (const auto &e : events)
    EXPECT_EQ(e.first, RX);
  EXPECT_EQ(events.back(), (std::pair<uint8_t, uint8_t>{RX, 200}));  // the new one is last: order kept
}

TEST_F(EventQueueTest, EvictsTheOldestLogFirst) {
  push(LOG, 1);
  push(LOG, 2);
  fill_rx(EVENT_CAPACITY - 2);
  ASSERT_EQ(push(RX, 200), EventQueue::Push::QUEUED);
  // The first log went; the second is still queued, ahead of the new rx.
  const auto events = drain();
  ASSERT_EQ(events.size(), EVENT_CAPACITY);
  EXPECT_EQ(events.front(), (std::pair<uint8_t, uint8_t>{LOG, 2}));
  EXPECT_EQ(stats.log_dropped, 1U);
}

TEST_F(EventQueueTest, LogNeverDisplacesAnRx) {
  fill_rx(EVENT_CAPACITY);
  EXPECT_EQ(push(LOG, 0), EventQueue::Push::DROPPED);
  EXPECT_EQ(stats.log_dropped, 1U);
  EXPECT_EQ(stats.rx_overflow, 0U);
  const auto events = drain();
  ASSERT_EQ(events.size(), EVENT_CAPACITY);
  for (const auto &e : events)
    EXPECT_EQ(e.first, RX);
}

TEST_F(EventQueueTest, ALogIsDroppedWhenTheQueueIsFullOfLogs) {
  for (size_t i = 0; i < EVENT_CAPACITY; i++)
    ASSERT_EQ(push(LOG, static_cast<uint8_t>(i)), EventQueue::Push::QUEUED);
  EXPECT_EQ(push(LOG, 99), EventQueue::Push::DROPPED);
  EXPECT_EQ(stats.log_dropped, 1U);
}

TEST_F(EventQueueTest, NewestRxIsDroppedWhenNoLogIsQueued) {
  fill_rx(EVENT_CAPACITY);
  EXPECT_EQ(push(RX, 200), EventQueue::Push::DROPPED);
  EXPECT_EQ(stats.rx_overflow, 1U);
  EXPECT_EQ(queue.pending_overflow(), 1U);
  const auto events = drain();
  for (size_t i = 0; i < EVENT_CAPACITY; i++)
    EXPECT_EQ(events[i].second, i);  // the oldest are kept
}

TEST_F(EventQueueTest, OtherFrameEventsAreDroppedLikeRx) {
  fill_rx(EVENT_CAPACITY);
  EXPECT_EQ(push(static_cast<uint8_t>(MsgType::FRAME_START), 0), EventQueue::Push::DROPPED);
  EXPECT_EQ(push(static_cast<uint8_t>(MsgType::RX_ABORT), 0), EventQueue::Push::DROPPED);
  EXPECT_EQ(stats.rx_overflow, 2U);
}

TEST_F(EventQueueTest, OverflowMarkerIsQueuedOnceSpaceFrees) {
  fill_rx(EVENT_CAPACITY);
  for (int i = 0; i < 3; i++)
    ASSERT_EQ(push(RX, 200), EventQueue::Push::DROPPED);
  QueuedEvent first;
  ASSERT_TRUE(queue.pop(first));  // frees a slot: the marker takes it
  EXPECT_EQ(queue.pending_overflow(), 0U);
  const auto events = drain();
  ASSERT_EQ(events.size(), EVENT_CAPACITY);  // (capacity - 1) rx + the marker
  EXPECT_EQ(events.back().first, RX_OVERFLOW);
  for (size_t i = 0; i + 1 < events.size(); i++)
    EXPECT_EQ(events[i].first, RX);
}

TEST_F(EventQueueTest, OverflowMarkerBodyIsTheDroppedCount) {
  fill_rx(EVENT_CAPACITY);
  for (int i = 0; i < 3; i++)
    push(RX, 200);
  QueuedEvent e;
  queue.pop(e);
  while (queue.pop(e) && e.msg_type != RX_OVERFLOW) {
  }
  ASSERT_EQ(e.msg_type, RX_OVERFLOW);
  codec::RxOverflow overflow;
  ASSERT_TRUE(codec::decode(e.body, e.len, overflow));
  EXPECT_EQ(overflow.dropped, 3);
}

TEST_F(EventQueueTest, TheMarkerKeepsItsPlaceAheadOfLaterFrames) {
  fill_rx(EVENT_CAPACITY);
  push(RX, 200);  // dropped
  QueuedEvent e;
  queue.pop(e);  // the marker takes the freed slot
  // The queue is at its event limit again, so this frame is dropped rather than jump the marker.
  EXPECT_EQ(push(RX, 201), EventQueue::Push::DROPPED);
  EXPECT_EQ(queue.pending_overflow(), 1U);
}

TEST_F(EventQueueTest, OverflowCountSaturatesAtU16AndTheRestIsReportedLater) {
  fill_rx(EVENT_CAPACITY);
  for (int i = 0; i < 70000; i++)
    push(RX, 200);
  EXPECT_EQ(queue.pending_overflow(), 70000U);
  QueuedEvent e;
  queue.pop(e);
  EXPECT_EQ(queue.pending_overflow(), 70000U - 0xFFFFU);
}

TEST_F(EventQueueTest, ClearEmptiesTheQueueAndTheOverflowCount) {
  fill_rx(EVENT_CAPACITY);
  push(RX, 200);
  queue.clear();
  EXPECT_EQ(queue.size(), 0U);
  EXPECT_EQ(queue.pending_overflow(), 0U);
  EXPECT_EQ(push(RX, 1), EventQueue::Push::QUEUED);
}

TEST(EventQueueClassification, RepliesAreExactlyTheCommandAnswers) {
  const MsgType replies[] = {MsgType::READY, MsgType::PARAMS_ACK, MsgType::ACK,  MsgType::TX_DONE,
                             MsgType::ERROR, MsgType::RSSI,       MsgType::STATS};
  const MsgType events[] = {MsgType::FRAME_START, MsgType::RX, MsgType::RX_ABORT, MsgType::LOG, MsgType::RX_OVERFLOW};
  for (MsgType t : replies)
    EXPECT_TRUE(::bridle::is_reply(static_cast<uint8_t>(t)));
  for (MsgType t : events)
    EXPECT_FALSE(::bridle::is_reply(static_cast<uint8_t>(t)));
}

}  // namespace
