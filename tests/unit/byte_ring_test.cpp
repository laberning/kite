/// @file byte_ring_test.cpp
/// @brief `core/byte_ring.h`: order, wrap-around, the full-ring rule and a two-thread handoff.
/// @ingroup kite_tests

#include "core/byte_ring.h"

#include <gtest/gtest.h>

#include <atomic>
#include <thread>
#include <vector>

namespace {

using kite::core::ByteRing;

/// Pops everything from @p ring.
std::vector<uint8_t> drain(ByteRing<8> &ring) {
  uint8_t buffer[16];
  const size_t n = ring.pop(buffer, sizeof(buffer));
  return {buffer, buffer + n};
}

TEST(ByteRing, StartsEmpty) {
  ByteRing<8> ring;
  EXPECT_EQ(ring.size(), 0U);
  EXPECT_TRUE(drain(ring).empty());
  EXPECT_EQ(ring.dropped(), 0U);
}

TEST(ByteRing, PopReturnsTheBytesInOrder) {
  ByteRing<8> ring;
  const uint8_t in[] = {1, 2, 3, 4};
  EXPECT_EQ(ring.push(in, sizeof(in)), 4U);
  EXPECT_EQ(ring.size(), 4U);
  EXPECT_EQ(drain(ring), (std::vector<uint8_t>{1, 2, 3, 4}));
  EXPECT_EQ(ring.size(), 0U);
}

TEST(ByteRing, PopTakesAtMostTheCapacityGiven) {
  ByteRing<8> ring;
  const uint8_t in[] = {1, 2, 3, 4, 5};
  ring.push(in, sizeof(in));
  uint8_t out[2];
  EXPECT_EQ(ring.pop(out, 2), 2U);
  EXPECT_EQ(out[0], 1);
  EXPECT_EQ(out[1], 2);
  EXPECT_EQ(ring.size(), 3U);
}

TEST(ByteRing, KeepsOrderAcrossTheWrap) {
  ByteRing<8> ring;
  const uint8_t first[] = {1, 2, 3, 4, 5, 6};
  ring.push(first, sizeof(first));
  uint8_t sink[6];
  ring.pop(sink, 6);  // read index 6: the next push wraps
  const uint8_t second[] = {7, 8, 9, 10, 11};
  EXPECT_EQ(ring.push(second, sizeof(second)), 5U);
  EXPECT_EQ(drain(ring), (std::vector<uint8_t>{7, 8, 9, 10, 11}));
}

TEST(ByteRing, FullRingTakesWhatFitsAndCountsTheRest) {
  ByteRing<8> ring;
  const uint8_t in[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
  EXPECT_EQ(ring.push(in, sizeof(in)), 8U);
  EXPECT_EQ(ring.dropped(), 2U);
  EXPECT_EQ(ring.push(in, 1), 0U);
  EXPECT_EQ(ring.dropped(), 3U);
  EXPECT_EQ(drain(ring), (std::vector<uint8_t>{0, 1, 2, 3, 4, 5, 6, 7}));  // the oldest bytes survive
}

TEST(ByteRing, FreesSpaceAsTheConsumerReads) {
  ByteRing<8> ring;
  const uint8_t in[8] = {};
  ring.push(in, sizeof(in));
  uint8_t out[3];
  ring.pop(out, 3);
  EXPECT_EQ(ring.push(in, 5), 3U);
  EXPECT_EQ(ring.dropped(), 2U);
}

TEST(ByteRing, DeliversEveryByteBetweenTwoThreads) {
  // The producer retries what does not fit, as nothing here may be lost; dropped() stays 0 because
  // it only offers what the consumer's reads have made room for.
  constexpr size_t TOTAL = 200000;
  ByteRing<64> ring;
  std::atomic<bool> go{false};
  std::thread producer([&] {
    while (!go.load()) {
    }
    size_t sent = 0;
    while (sent < TOTAL) {
      uint8_t byte = static_cast<uint8_t>(sent * 7);
      // Offer one byte at a time and wait for room, so the consumer's pace never causes a drop.
      while (ring.size() == 64) {
      }
      sent += ring.push(&byte, 1);
    }
  });
  go.store(true);
  size_t received = 0;
  bool in_order = true;
  while (received < TOTAL) {
    uint8_t chunk[16];
    const size_t n = ring.pop(chunk, sizeof(chunk));
    for (size_t i = 0; i < n; i++)
      in_order = in_order && chunk[i] == static_cast<uint8_t>((received + i) * 7);
    received += n;
  }
  producer.join();
  EXPECT_TRUE(in_order);
  EXPECT_EQ(ring.dropped(), 0U);
}

}  // namespace
