/// @file nrf52840_uarte_rx_test.cpp
/// @brief models::nrf52840::UarteRxStream and RxdrdySettle on a model of the UARTE in time (FakeUarte): a byte that
/// arrives at any point of a partial hand-over, of a buffer switch or of an interrupt is kept; what the receiver cannot
/// keep is counted; the count's wrap and the ring's overflow.
///
/// What only the bench can show: that `RXDRDY` really precedes the RAM write by no more than a character time, that the
/// count and the DMA stay in step under real bus load, and the interrupt latency the critical sections cause.
/// @ingroup kite_tests

#include "models/nrf52840_uarte_rx.h"

#include "support/fake_uarte.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace {

using kite::test::FakeUarte;
using namespace kite::models::nrf52840;

/// A recognisable byte sequence of @p n bytes starting at the value @p first (never repeating within a buffer pair).
std::vector<uint8_t> pattern(size_t n, uint8_t first = 1) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i < n; i++)
    out.push_back(static_cast<uint8_t>(first + i * 7U + 3U));
  return out;
}

// === RxdrdySettle ===

TEST(RxdrdySettle, ReleasesASampleOnlyOnceItIsACharacterTimeOld) {
  RxdrdySettle settle(10);
  settle.reset(100, 1000);
  EXPECT_EQ(settle.update(105, 1005), 100U) << "nothing before the start moves";
  EXPECT_EQ(settle.update(106, 1010), 100U)
      << "the waiting sample is the start's, 10 µs old: released, but it is the start";
  EXPECT_EQ(settle.update(109, 1015), 100U);
  EXPECT_EQ(settle.update(110, 1020), 106U) << "the sample taken at 1010 is released at 1020";
  EXPECT_EQ(settle.update(112, 1029), 106U) << "the sample taken at 1020 is 9 µs old";
  EXPECT_EQ(settle.update(113, 1030), 110U);
}

TEST(RxdrdySettle, NeverReleasesACountThatIsYoungerThanTheSettleTime) {
  RxdrdySettle settle(87);  // 115200 baud
  settle.reset(0, 0);
  uint32_t count = 0;
  for (uint32_t t = 1; t < 2000; t++) {
    count += t % 3 == 0 ? 1U : 0U;  // a byte every 3 µs, faster than any link: the settle time is what is tested
    const uint32_t released = settle.update(count, t);
    // The count at time t - 87 is what was taken at the latest 87 µs ago.
    uint32_t count_then = 0;
    for (uint32_t u = 1; u + 87 <= t; u++)
      count_then += u % 3 == 0 ? 1U : 0U;
    EXPECT_LE(released, count_then) << "at " << t;
  }
}

TEST(RxdrdySettle, SurvivesTheCountAndTheClockWrapping) {
  RxdrdySettle settle(10);
  settle.reset(0xFFFFFFFEU, 0xFFFFFFF0U);
  EXPECT_EQ(settle.update(0xFFFFFFFFU, 0xFFFFFFF8U), 0xFFFFFFFEU);
  EXPECT_EQ(settle.update(0x00000001U, 0x00000003U), 0xFFFFFFFEU) << "the start is released: the clock wrapped";
  EXPECT_EQ(settle.update(0x00000002U, 0x0000000DU), 0x00000001U) << "the sample taken after the wrap";
}

// === UarteRxStream, driven by the model of the UARTE ===

TEST(UarteRxStream, ACommandIsHandedOverWithoutTheBufferFillingAndItsBytesAreInPlace) {
  FakeUarte uarte({});
  const std::vector<uint8_t> command = pattern(12);
  uarte.send(command, 100);
  uarte.run_until(400);
  EXPECT_EQ(uarte.values(), command);
  EXPECT_EQ(uarte.stream().lost(), 0U);
  EXPECT_LE(uarte.delivered().back().at_us, 100U + 12 * 10U + 2 * (10U + 7U) + 7U) << "a command waits no 300 µs";
}

TEST(UarteRxStream, ABytePerCharacterTimeStreamAcrossManyBuffersArrivesWhole) {
  FakeUarte::Timing timing;
  FakeUarte uarte(timing);
  const std::vector<uint8_t> stream = pattern(1000);
  uarte.send(stream, 50);
  uarte.run_until(50 + 1000 * 10U + 300);
  EXPECT_EQ(uarte.values(), stream);
  EXPECT_EQ(uarte.stream().lost(), 0U);
  EXPECT_FALSE(uarte.handler_too_late());
}

TEST(UarteRxStream, ACommandStartingAtAnyPointOfTheBufferCycleAndAnyPhaseOfTheMainLoopIsKept) {
  // The prefix fills the buffers up to a chosen point (so the command straddles a buffer switch for some offsets), and
  // the command's start is swept over every µs of one main-loop period against the loop's phase.
  size_t runs = 0;
  for (uint32_t write_delay : {0U, 5U, 9U}) {
    for (uint32_t latency : {0U, 1U, 78U}) {
      for (size_t prefix = 0; prefix <= 130; prefix++) {
        for (uint32_t phase = 0; phase < 7; phase++) {
          FakeUarte::Timing timing;
          timing.write_delay_us = write_delay;
          timing.interrupt_latency_us = latency;
          timing.loop_phase_us = phase;
          FakeUarte uarte(timing);
          std::vector<uint8_t> stream = pattern(prefix);
          const std::vector<uint8_t> command = pattern(20, 200);
          stream.insert(stream.end(), command.begin(), command.end());
          uarte.send(stream, 30 + phase * 3);
          uarte.run_until(30 + phase * 3 + static_cast<uint32_t>(stream.size()) * 10U + 400U);
          ASSERT_EQ(uarte.values(), stream)
              << "prefix " << prefix << " phase " << phase << " latency " << latency << " write delay " << write_delay;
          ASSERT_EQ(uarte.stream().lost(), 0U);
          ASSERT_FALSE(uarte.handler_too_late());
          runs++;
        }
      }
    }
  }
  EXPECT_EQ(runs, 3U * 3U * 131U * 7U);
}

TEST(UarteRxStream, ASecondCommandSentAnyTimeAfterTheFirstIsKeptWhereverTheFirstIsBeingHandedOver) {
  // The case the receiver used to lose: a command, then a pause, then the next. The pause sweeps from back to back to
  // well beyond the old 300 µs flush, in 1 µs steps, against the settle time and the loop pass.
  size_t runs = 0;
  for (uint32_t gap = 0; gap <= 700; gap++) {
    for (uint32_t latency : {0U, 78U}) {
      FakeUarte::Timing timing;
      timing.interrupt_latency_us = latency;
      timing.write_delay_us = 8;
      FakeUarte uarte(timing);
      const std::vector<uint8_t> first = pattern(9, 1);
      const std::vector<uint8_t> second = pattern(9, 100);
      uarte.send(first, 100);
      const uint32_t first_end = 100 + 9 * 10U;
      uarte.send(second, first_end + gap + 10);
      uarte.run_until(first_end + gap + 10 + 9 * 10U + 400U);
      std::vector<uint8_t> expected = first;
      expected.insert(expected.end(), second.begin(), second.end());
      ASSERT_EQ(uarte.values(), expected) << "gap " << gap << " latency " << latency;
      runs++;
    }
  }
  EXPECT_EQ(runs, 701U * 2U);
}

TEST(UarteRxStream, EveryByteIsAvailableWithinTheSettleTimeAndTwoLoopPassesOfItsArrival) {
  FakeUarte::Timing timing;
  timing.write_delay_us = 9;
  FakeUarte uarte(timing);
  const std::vector<uint8_t> stream = pattern(300);
  uarte.send(stream, 100);
  uarte.run_until(100 + 300 * 10U + 300);
  ASSERT_EQ(uarte.values(), stream);
  for (size_t i = 0; i < stream.size(); i++) {
    const uint32_t arrival = 100 + static_cast<uint32_t>(i) * 10U;
    EXPECT_LE(uarte.delivered()[i].at_us,
              arrival + 2 * (timing.char_us + timing.loop_period_us) + timing.loop_period_us)
        << "byte " << i;
  }
}

TEST(UarteRxStream, AMainLoopThatStallsForSeveralBuffersLosesNothingWhileTheRingHasRoom) {
  FakeUarte::Timing timing;
  timing.interrupt_latency_us = 600;  // just inside a buffer's 640 µs
  timing.main_stall_from_us = 200;
  timing.main_stall_until_us = 4000;
  FakeUarte uarte(timing);
  const std::vector<uint8_t> stream = pattern(300);  // 3 ms of full-rate input, inside the 512-byte ring
  uarte.send(stream, 100);
  uarte.run_until(100 + 300 * 10U + 4000U);
  EXPECT_EQ(uarte.values(), stream);
  EXPECT_EQ(uarte.stream().lost(), 0U);
  EXPECT_FALSE(uarte.handler_too_late());
}

TEST(UarteRxStream, ABytePastTheRingIsCountedLost) {
  FakeUarte::Timing timing;
  timing.main_stall_from_us = 0;
  timing.main_stall_until_us = 100000;
  FakeUarte uarte(timing);
  const std::vector<uint8_t> stream = pattern(UARTE_RX_RING + 128);
  uarte.send(stream, 50);
  uarte.run_until(50 + static_cast<uint32_t>(stream.size()) * 10U + 300U);
  EXPECT_GT(uarte.stream().lost(), 0U) << "the ring held " << UARTE_RX_RING << " bytes of " << stream.size();
}

TEST(UarteRxStream, AByteTheHardwareCountedAndNeverStoredIsCountedAndNothingAfterItIsMisread) {
  // The overrun case: one byte counted by RXDRDY and lost before the DMA stored it. The count runs ahead of the buffer
  // by one from there, so the model must not hand over a byte the DMA did not write.
  size_t runs = 0;
  for (size_t lost_at = 0; lost_at < 200; lost_at += 3) {
    FakeUarte::Timing timing;
    timing.write_delay_us = 6;
    FakeUarte uarte(timing);
    const std::vector<uint8_t> stream = pattern(400);
    std::vector<uint8_t> expected;
    for (size_t i = 0; i < stream.size(); i++) {
      uarte.send({stream[i]}, 50 + static_cast<uint32_t>(i) * 10U);
      if (i == lost_at)
        uarte.drop_last_queued_byte();
      else
        expected.push_back(stream[i]);
    }
    uarte.run_until(50 + 400 * 10U + 1200U);
    ASSERT_EQ(uarte.values(), expected) << "lost byte " << lost_at;
    ASSERT_EQ(uarte.stream().lost(), 1U) << "lost byte " << lost_at;
    runs++;
  }
  EXPECT_GT(runs, 60U);
}

TEST(UarteRxStream, TheCountWrappingAt2To32IsHarmless) {
  UarteRxStream stream;
  stream.begin(0xFFFFFFF0U);
  uint8_t *buffer = stream.buffer(0);
  for (size_t i = 0; i < 40; i++)
    buffer[i] = static_cast<uint8_t>(i + 1);
  stream.deliver_partial(0xFFFFFFF0U + 40U, false);  // wraps through 2^32 inside the buffer
  uint8_t out[64];
  ASSERT_EQ(stream.read(out, sizeof(out)), 40U);
  EXPECT_EQ(out[39], 40);
  stream.deliver_partial(0xFFFFFFF0U + 40U, false);
  EXPECT_EQ(stream.read(out, sizeof(out)), 0U) << "a count that has not moved hands over nothing";
  for (size_t i = 40; i < UARTE_RX_CHUNK; i++)
    buffer[i] = static_cast<uint8_t>(i + 1);
  stream.buffer_ended(0xFFFFFFF0U + 64U, UARTE_RX_CHUNK);
  ASSERT_EQ(stream.read(out, sizeof(out)), 24U) << "the end of the buffer hands over only what was not handed over";
  EXPECT_EQ(out[0], 41);
  EXPECT_EQ(stream.lost(), 0U);
  EXPECT_EQ(stream.filling(), 1U);
}

TEST(UarteRxStream, ABaseSetTooHighByAByteInFlightAtTheEndOfABufferIsPutRightAtTheNextEnd) {
  // A byte counted before ENDRX and written into the next buffer (a write slower than the settle rule allows) makes
  // the count at the end one too high: it reads as one lost byte, and the next buffer starts one byte late. The ENDRX
  // after it must take the base from its own capture, or every later buffer would hand over one byte too few until it
  // ends, and a command's last byte would wait for the host's next one.
  UarteRxStream stream;
  stream.begin(0);
  uint8_t out[2 * UARTE_RX_CHUNK];
  stream.buffer_ended(UARTE_RX_CHUNK + 1, UARTE_RX_CHUNK);  // the next buffer's first byte was counted in flight
  ASSERT_EQ(stream.read(out, sizeof(out)), UARTE_RX_CHUNK);
  EXPECT_EQ(stream.lost(), 1U);
  stream.buffer_ended(2 * UARTE_RX_CHUNK, UARTE_RX_CHUNK);  // this end is exact again
  ASSERT_EQ(stream.read(out, sizeof(out)), UARTE_RX_CHUNK);
  uint8_t *buffer = stream.buffer(stream.filling());
  for (size_t i = 0; i < 5; i++)
    buffer[i] = static_cast<uint8_t>(i + 1);
  stream.deliver_partial(2 * UARTE_RX_CHUNK + 5, false);
  ASSERT_EQ(stream.read(out, sizeof(out)), 5U) << "the base follows the count at the last end";
  EXPECT_EQ(out[4], 5);
  EXPECT_EQ(stream.lost(), 1U);
}

TEST(UarteRxStream, AfterAnOverrunFlagTheFillingBufferIsHandedOverOnlyAtItsEnd) {
  UarteRxStream stream;
  stream.begin(0);
  uint8_t *buffer = stream.buffer(0);
  for (size_t i = 0; i < UARTE_RX_CHUNK; i++)
    buffer[i] = static_cast<uint8_t>(i + 1);
  uint8_t out[UARTE_RX_CHUNK];
  stream.deliver_partial(10, false);
  ASSERT_EQ(stream.read(out, sizeof(out)), 10U);
  stream.deliver_partial(20, true);
  EXPECT_EQ(stream.read(out, sizeof(out)), 0U) << "the count may run ahead of the buffer after an overrun";
  stream.deliver_partial(30, false);
  EXPECT_EQ(stream.read(out, sizeof(out)), 0U) << "the hold lasts until the buffer ends";
  stream.buffer_ended(UARTE_RX_CHUNK + 1, UARTE_RX_CHUNK);
  ASSERT_EQ(stream.read(out, sizeof(out)), UARTE_RX_CHUNK - 10);
  EXPECT_EQ(out[0], 11);
  EXPECT_EQ(stream.lost(), 1U);
  stream.deliver_partial(UARTE_RX_CHUNK + 1 + 3, false);
  EXPECT_EQ(stream.read(out, sizeof(out)), 3U) << "partial hand-over resumes with the next buffer";
}

TEST(UarteRxStream, ACountBehindTheBufferOrAheadOfItHandsOverNothingBeyondTheBuffer) {
  UarteRxStream stream;
  stream.begin(1000);
  stream.deliver_partial(999, false);  // behind the start: the buffer ended and the interrupt moved on
  uint8_t out[UARTE_RX_CHUNK + 8];
  EXPECT_EQ(stream.read(out, sizeof(out)), 0U);
  stream.deliver_partial(1000 + 500, false);  // far ahead: the interrupt has not run yet
  EXPECT_EQ(stream.read(out, sizeof(out)), UARTE_RX_CHUNK);
}

}  // namespace
