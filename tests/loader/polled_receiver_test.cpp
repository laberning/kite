/// @file polled_receiver_test.cpp
/// @brief The loader's PolledReceiver on a model of the UARTE in time: frames at 1 Mbaud back to back arrive whole
/// across many buffers and ring wraps, a poll held up for less than a buffer's time loses nothing, one held up longer
/// is counted, and a counted-and-never-stored byte is counted.
///
/// What only a board shows: that the chip keeps the count and the DMA in step with the poll as modelled here.
/// @ingroup kite_tests

#include "loader/polled_receiver.h"

#include "support/fake_polled_uarte.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace {

using kite::test::FakePolledUarte;
using kite::models::nrf52840::UARTE_RX_CHUNK;
using kite::models::nrf52840::UARTE_RX_RING;

/// @p n recognisable bytes starting from @p first.
std::vector<uint8_t> pattern(size_t n, uint8_t first = 1) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i < n; i++)
    out.push_back(static_cast<uint8_t>(first + i * 7U + 3U));
  return out;
}

/// The default timing with a poll period @p period_us.
FakePolledUarte::Timing polling_every(uint32_t period_us) {
  FakePolledUarte::Timing timing;
  timing.poll_period_us = period_us;
  return timing;
}

/// The default timing with no poll between @p from_us and @p until_us.
FakePolledUarte::Timing stalled(uint32_t from_us, uint32_t until_us) {
  FakePolledUarte::Timing timing;
  timing.stall_from_us = from_us;
  timing.stall_until_us = until_us;
  return timing;
}

TEST(PolledReceiver, FramesBackToBackAt1MbaudAcrossManyBuffersAndRingWrapsAllArriveInOrder) {
  FakePolledUarte uart(FakePolledUarte::Timing{});
  std::vector<uint8_t> sent;
  uint32_t t = 100;
  // 80 full-size frames with no gap: 11 200 bytes, 22 ring sizes and 175 buffer changes. Polls are read as they come,
  // so the ring never holds more than a few frames.
  for (int frame = 0; frame < 80; frame++) {
    const std::vector<uint8_t> bytes = pattern(140, static_cast<uint8_t>(frame));
    uart.send(bytes, t);
    sent.insert(sent.end(), bytes.begin(), bytes.end());
    t += 140 * 10;
  }
  uart.run_until(t + 2000);
  EXPECT_EQ(uart.received(), sent);
  EXPECT_EQ(uart.lost(), 0u);
}

TEST(PolledReceiver, EveryPollPeriodUpToAThirdOfABuffersTimeKeepsEveryByte) {
  for (uint32_t period = 1; period <= UARTE_RX_CHUNK * 10 / 3; period += 13) {
    FakePolledUarte uart(polling_every(period));
    const std::vector<uint8_t> sent = pattern(2000);
    uart.send(sent, 50);
    uart.run_until(50 + 2000 * 10 + 3000);
    EXPECT_EQ(uart.received(), sent) << "poll period " << period;
    EXPECT_EQ(uart.lost(), 0u) << "poll period " << period;
  }
}

TEST(PolledReceiver, ABufferSwitchBetweenAPollsReadOfEndrxAndOfRxstartedLosesNothing) {
  // ENDRX and RXSTARTED of a buffer switch are raised together. A poll that reads ENDRX just before and RXSTARTED just
  // after them must not name the wrong buffer for the transfer after the next; sweeping the poll's period and phase
  // puts that read gap on a buffer boundary in some runs.
  for (uint32_t period = 2; period <= 40; period++) {
    for (uint32_t start = 0; start < period; start++) {
      FakePolledUarte::Timing timing;
      timing.poll_period_us = period;
      timing.read_gap_us = 1;
      FakePolledUarte uart(timing);
      const std::vector<uint8_t> sent = pattern(900);
      uart.send(sent, 100 + start);
      uart.run_until(100 + 900 * 10 + 1500);
      ASSERT_EQ(uart.received(), sent) << "poll period " << period << " start " << start;
      ASSERT_EQ(uart.lost(), 0u) << "poll period " << period << " start " << start;
    }
  }
}

TEST(PolledReceiver, AFrameStartingAtAnyPointOfTheBufferCycleIsKept) {
  for (uint32_t offset = 0; offset < UARTE_RX_CHUNK * 10; offset += 3) {
    FakePolledUarte uart(FakePolledUarte::Timing{});
    const std::vector<uint8_t> first = pattern(offset / 10 + 1);
    const std::vector<uint8_t> second = pattern(140, 9);
    uart.send(first, 20);
    uart.send(second, 20 + static_cast<uint32_t>(first.size()) * 10);  // back to back with the first
    uart.run_until(20 + static_cast<uint32_t>(first.size() + second.size()) * 10 + 500);
    std::vector<uint8_t> expected = first;
    expected.insert(expected.end(), second.begin(), second.end());
    EXPECT_EQ(uart.received(), expected) << "offset " << offset;
  }
}

TEST(PolledReceiver, APollHeldUpForLessThanABuffersTimeLosesNothingWhileTheHostSends) {
  // The longest hold the rule allows is a buffer's time minus what the double-buffered pointer needs: 600 µs here.
  FakePolledUarte uart(stalled(1000, 1600));
  const std::vector<uint8_t> sent = pattern(1000);
  uart.send(sent, 50);
  uart.run_until(50 + 1000 * 10 + 2000);
  EXPECT_EQ(uart.received(), sent);
  EXPECT_EQ(uart.lost(), 0u);
}

TEST(PolledReceiver, APollHeldUpForSeveralBuffersWhileTheHostSendsIsCountedAndTheNextFrameIsClean) {
  FakePolledUarte uart(stalled(1000, 3500));
  const std::vector<uint8_t> flood = pattern(600);
  uart.send(flood, 50);
  const std::vector<uint8_t> next = pattern(140, 77);
  uart.send(next, 50 + 600 * 10 + 5000);  // after a quiet time, a frame the receiver must catch whole
  uart.run_until(50 + 600 * 10 + 5000 + 140 * 10 + 1000);
  EXPECT_GT(uart.lost(), 0u);
  ASSERT_GE(uart.received().size(), next.size());
  const std::vector<uint8_t> tail(uart.received().end() - static_cast<long>(next.size()), uart.received().end());
  EXPECT_EQ(tail, next);
}

TEST(PolledReceiver, AByteTheHardwareCountedAndNeverStoredIsCountedLostAndNothingAfterItIsMisread) {
  FakePolledUarte uart(FakePolledUarte::Timing{});
  const std::vector<uint8_t> sent = pattern(300);
  uart.send(sent, 50);
  uart.drop_last_queued_byte();  // the last of them: the 300th
  const std::vector<uint8_t> after = pattern(200, 5);
  uart.send(after, 50 + 300 * 10 + 400);
  uart.run_until(50 + 300 * 10 + 400 + 200 * 10 + 1500);
  EXPECT_GE(uart.lost(), 1u);
  // Everything that was stored arrived once and in order: the received bytes are a subsequence of sent + after.
  std::vector<uint8_t> all = sent;
  all.insert(all.end(), after.begin(), after.end());
  size_t at = 0;
  for (const uint8_t b : uart.received()) {
    while (at < all.size() && all[at] != b)
      at++;
    ASSERT_LT(at, all.size());
    at++;
  }
}

TEST(PolledReceiver, ABytePastTheRingIsCountedWhenNobodyReads) {
  // A model whose loop does not run for the whole transfer: the ring is not drained and fills.
  FakePolledUarte uart(stalled(0, 100000));
  uart.send(pattern(UARTE_RX_RING + 300), 10);
  uart.run_until(100000 + 100);
  EXPECT_GT(uart.lost(), 0u);
}

}  // namespace
