/// @file sim_link_test.cpp
/// @brief `sim/sim_link.h`: bytes in both directions, timestamps, and a held link that fills and
/// then accepts nothing.
/// @ingroup kite_tests

#include "sim/sim_link.h"

#include <gtest/gtest.h>

namespace {

using kite::sim::SimClock;
using kite::sim::SimLink;

/// All bytes of @p chunks joined.
std::vector<uint8_t> joined(const std::vector<SimLink::Chunk> &chunks) {
  std::vector<uint8_t> out;
  for (const auto &c : chunks)
    out.insert(out.end(), c.bytes.begin(), c.bytes.end());
  return out;
}

TEST(SimLink, ReadReturnsWhatWasInjectedInOrderAndAtMostTheCapacity) {
  SimClock clock;
  SimLink link(clock);
  link.inject({1, 2, 3, 4, 5});
  uint8_t buffer[3];
  EXPECT_EQ(link.read(buffer, sizeof(buffer)), 3U);
  EXPECT_EQ(buffer[0], 1);
  EXPECT_EQ(buffer[2], 3);
  EXPECT_EQ(link.read(buffer, sizeof(buffer)), 2U);
  EXPECT_EQ(buffer[1], 5);
  EXPECT_EQ(link.read(buffer, sizeof(buffer)), 0U);
}

TEST(SimLink, WritesReachTheHostAtOnceStampedWithTheirTime) {
  SimClock clock;
  SimLink link(clock);
  const uint8_t a[] = {1, 2};
  const uint8_t b[] = {3};
  clock.advance_to(100);
  EXPECT_EQ(link.write(a, sizeof(a)), 2U);
  clock.advance_to(250);
  EXPECT_EQ(link.write(b, sizeof(b)), 1U);
  const auto out = link.take_output();
  ASSERT_EQ(out.size(), 2U);
  EXPECT_EQ(out[0].t_us, 100U);
  EXPECT_EQ(out[0].bytes, (std::vector<uint8_t>{1, 2}));
  EXPECT_EQ(out[1].t_us, 250U);
  EXPECT_TRUE(link.take_output().empty());  // taken means forgotten
}

TEST(SimLink, WritesInTheSameMicrosecondShareAChunk) {
  SimClock clock;
  SimLink link(clock);
  const uint8_t a[] = {1};
  link.write(a, 1);
  link.write(a, 1);
  const auto out = link.take_output();
  ASSERT_EQ(out.size(), 1U);
  EXPECT_EQ(out[0].bytes.size(), 2U);
}

TEST(SimLink, AHeldLinkTakesBytesUpToItsCapacityAndThenNothing) {
  SimClock clock;
  SimLink link(clock, 10);
  link.set_hold(true);
  const uint8_t bytes[8] = {};
  EXPECT_EQ(link.write(bytes, 8), 8U);
  EXPECT_EQ(link.write(bytes, 8), 2U);  // only the room left
  EXPECT_EQ(link.write(bytes, 8), 0U);
  EXPECT_EQ(link.buffered(), 10U);
  EXPECT_TRUE(link.take_output().empty());  // the host sees none of it
}

TEST(SimLink, ReleasingAHoldDeliversTheQueuedBytesAtTheReleaseTime) {
  SimClock clock;
  SimLink link(clock, 10);
  link.set_hold(true);
  const uint8_t bytes[] = {7, 8, 9};
  clock.advance_to(100);
  link.write(bytes, 3);
  clock.advance_to(400);
  link.set_hold(false);
  const auto out = link.take_output();
  ASSERT_EQ(out.size(), 1U);
  EXPECT_EQ(out[0].t_us, 400U);
  EXPECT_EQ(out[0].bytes, (std::vector<uint8_t>{7, 8, 9}));
  EXPECT_EQ(link.buffered(), 0U);
  EXPECT_EQ(link.write(bytes, 3), 3U);  // draining again
}

TEST(SimLink, HasOutputSeesDeliveredBytesUntilTheyAreTaken) {
  SimClock clock;
  SimLink link(clock);
  EXPECT_FALSE(link.has_output());
  const uint8_t byte = 1;
  link.write(&byte, 1);
  EXPECT_TRUE(link.has_output());
  link.take_output();
  EXPECT_FALSE(link.has_output());
}

TEST(SimLink, AHeldLinkWithoutCapacityTakesNothing) {
  SimClock clock;
  SimLink link(clock);
  link.set_capacity(0);
  link.set_hold(true);
  const uint8_t bytes[4] = {};
  EXPECT_EQ(link.write(bytes, 4), 0U);
  EXPECT_FALSE(link.has_output());
}

TEST(SimLink, HoldDoesNotAffectWhatTheHostSends) {
  SimClock clock;
  SimLink link(clock);
  link.set_hold(true);
  link.inject({1});
  uint8_t byte = 0;
  EXPECT_EQ(link.read(&byte, 1), 1U);
}

TEST(SimLink, ResetDropsEverythingInBothDirectionsAndReleasesTheHold) {
  SimClock clock;
  SimLink link(clock, 4);
  link.inject({1, 2});
  link.set_hold(true);
  const uint8_t bytes[] = {5};
  link.write(bytes, 1);
  link.reset();
  uint8_t byte = 0;
  EXPECT_EQ(link.read(&byte, 1), 0U);
  EXPECT_FALSE(link.held());
  EXPECT_EQ(link.buffered(), 0U);
  EXPECT_TRUE(joined(link.take_output()).empty());
}

}  // namespace
