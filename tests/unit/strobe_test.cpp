/// @file strobe_test.cpp
/// @brief `core/strobe.h`: the slot formula and the counter of spec §5 against the two io vectors,
/// the ns-resolution drift bound, late and skipped slots, the clear-channel check going with the
/// first frame sent, and which frame gets the preamble and `then_rx`.
/// @ingroup kite_tests

#include "core/strobe.h"

#include "core/profile_802154.h"
#include "support/fake_hal.h"
#include "support/vectors.h"
#include "support/wire.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {

using namespace kite::core;
using namespace kite::test;
namespace codec = kite::codec;
namespace hal = kite::hal;

constexpr uint32_t CH20 = 2450000000U;
constexpr uint32_t SLOT_AIR_US = 352;  ///< A 3-byte template on air: (4+1+1+3+2) * 32 µs.

/// The spec's long wake-up train (vector `tx_io2g4_wake_strobe`): its values are read from the vector, so the tests
/// below follow it.
const codec::Strobe &long_train() {
  static const codec::Strobe train = kite::test::io_long_strobe();
  return train;
}
/// Frames in the long train.
uint16_t long_count() { return long_train().count; }
/// The long train's period, in µs.
double period_us() { return long_train().period_ns / 1000.0; }
/// The long train's gap from its last strobe frame to the main frame, in µs.
double main_gap_us() { return long_train().main_gap_ns / 1000.0; }

/// A strobe on a fake radio, with the driver a port would be: it ends each frame the strobe handed
/// over, at its start plus its airtime, and lets the test delay chosen frames.
class StrobeTest : public ::testing::Test {
 public:
  FakePlatform platform;
  FakeRadio chip;
  Strobe strobe{chip, platform};
  std::vector<uint8_t> tmpl{0, 0, 0};
  std::vector<uint8_t> payload{1, 0x69, 0x6F, 0x0A, 0x00, 0xFE, 0xDC, 0xBA, 0x12, 0x34, 0x56, 0x00, 0x01, 0x03};

  /// The strobe of the io wake-up train (spec vector `tx_io2g4_wake_strobe`) with @p count frames.
  codec::Strobe io_strobe(uint16_t count) {
    return kite::test::io_strobe(count, tmpl.data(), static_cast<uint8_t>(tmpl.size()));
  }

  /// A strobe with a period that is no whole number of µs, with @p count frames.
  codec::Strobe fractional_strobe(uint16_t count) {
    return kite::test::fractional_period_strobe(count, tmpl.data(), static_cast<uint8_t>(tmpl.size()));
  }

  /// The main frame as the radio builds it: everything but the start.
  hal::TxRequest main_frame(bool then_rx = true) {
    hal::TxRequest r;
    r.freq_hz = CH20;
    r.psdu = payload.data();
    r.len = static_cast<uint8_t>(payload.size());
    r.then_rx = then_rx;
    return r;
  }

  /// The counter written into transmission @p i.
  uint16_t counter_of(size_t i) const {
    const auto &p = chip.transmissions_.at(i).payload;
    return static_cast<uint16_t>(p.at(1) << 8 | p.at(2));
  }
  /// When frame @p i was asked to start.
  uint32_t start_of(size_t i) const { return chip.transmissions_.at(i).request.start_us; }

  /// Ends the frame in flight as the chip would, @p delay_us after it was due to end, and returns
  /// what the strobe says.
  Strobe::Progress finish_frame(uint32_t delay_us = 0) {
    const auto &request = chip.transmissions_.back().request;
    const uint32_t airtime = request.len == payload.size() ? ieee802154::tx_airtime_us(request.len) : SLOT_AIR_US;
    const uint32_t start = is_before(request.start_us, platform.now_) ? platform.now_ : request.start_us;
    platform.now_ = start + airtime + delay_us;
    return strobe.on_frame_done();
  }

  /// Runs the strobe to its end on time, returning the number of frames handed over.
  size_t run_to_end() {
    while (strobe.active()) {
      if (finish_frame() == Strobe::Progress::MAIN_DONE)
        break;
    }
    return chip.transmissions_.size();
  }
};

// === The spec's io vectors ===

/// Starts the strobe of the spec vector @p name, as the radio would for that `tx`.
void start_vector(StrobeTest &t, const char *name) {
  codec::Tx tx;
  const std::vector<uint8_t> body = vector_body(name);
  ASSERT_TRUE(codec::decode(body.data(), body.size(), tx)) << name;
  ASSERT_TRUE(tx.has_strobe());
  hal::TxRequest main;
  main.freq_hz = tx.freq_hz;
  main.psdu = tx.payload;
  main.len = tx.payload_len;
  main.then_rx = tx.then_rx();
  t.platform.now_ = 10000;
  t.strobe.start(tx.strobe, main, std::nullopt);
  t.run_to_end();
}

TEST_F(StrobeTest, VectorLongWakeTrainCountsDown509To0ThenSendsTheMainFrame) {
  start_vector(*this, "tx_io2g4_wake_strobe");
  ASSERT_EQ(long_count(), 510U);
  ASSERT_EQ(chip.transmissions_.size(), 511U);  // 510 strobe frames and the main frame
  for (size_t k = 0; k < 510; k++) {
    ASSERT_EQ(chip.transmissions_[k].payload.size(), 3U) << "slot " << k;
    EXPECT_EQ(chip.transmissions_[k].payload[0], 0) << "slot " << k;
    EXPECT_EQ(counter_of(k), 509 - k) << "slot " << k;
  }
  EXPECT_EQ(chip.transmissions_[510].payload.size(), 14U);
  EXPECT_EQ(strobe.sent(), 510U);
  EXPECT_EQ(strobe.late(), 0U);
}

TEST_F(StrobeTest, VectorLongWakeTrainHasTheMeasuredTiming) {
  start_vector(*this, "tx_io2g4_wake_strobe");
  for (size_t k = 1; k < 510; k++)
    EXPECT_EQ(start_of(k) - start_of(k - 1), 1000U) << "slot " << k;  // one frame per 1000 µs
  EXPECT_EQ(start_of(510) - start_of(509), 1036U);                    // the main frame 1036 µs after the last one
}

TEST_F(StrobeTest, VectorShortWakeTrainCountsDown7To0) {
  start_vector(*this, "tx_io2g4_short_wake_strobe");
  ASSERT_EQ(chip.transmissions_.size(), 9U);
  for (size_t k = 0; k < 8; k++)
    EXPECT_EQ(counter_of(k), 7 - k) << "slot " << k;
}

// === The slot formula ===

TEST_F(StrobeTest, EverySlotStartsWithinHalfAMicrosecondOfItsNanosecondPlan) {  // 512 slots, no drift
  platform.now_ = 1000;
  const uint32_t t_main = 1000 + 1000000;
  const codec::Strobe fractional = fractional_strobe(512);  // a period of 976.563 µs: a µs grid would drift 0.29 ms
  strobe.start(fractional, main_frame(), t_main);
  ASSERT_EQ(run_to_end(), 513U);
  for (size_t k = 0; k < 512; k++) {
    // T_main - main_gap - (count - 1 - k) * period, in exact ns, then µs as a real number.
    const double plan_us = t_main - fractional.main_gap_ns / 1000.0 - (511 - k) * fractional.period_ns / 1000.0;
    EXPECT_LE(std::fabs(start_of(k) - plan_us), 0.5) << "slot " << k;
  }
  EXPECT_EQ(start_of(512), t_main);
}

TEST_F(StrobeTest, TheFirstSlotStartsAsSoonAsTheRadioCanWithoutAGivenTMain) {
  platform.now_ = 50000;
  strobe.start(io_strobe(8), main_frame(), std::nullopt);
  const uint32_t earliest = 50000 + chip.info().tx_lead_us();
  EXPECT_GE(start_of(0), earliest);
  EXPECT_LE(start_of(0), earliest + 1);
  EXPECT_LE(start_of(0) - 50000, 1000U);  // spec §5: the start-latency bound
  run_to_end();
  EXPECT_EQ(strobe.late(), 0U);
}

TEST_F(StrobeTest, TheMainFrameStartsGapAfterTheLastSlotWithoutAGivenTMain) {
  platform.now_ = 50000;
  strobe.start(io_strobe(8), main_frame(), std::nullopt);
  run_to_end();
  const double last_to_main_us = start_of(8) - start_of(7);
  EXPECT_LE(std::fabs(last_to_main_us - main_gap_us()), 1.0);
}

TEST_F(StrobeTest, TheMainFrameStartsAtTMainAndCarriesItsOwnSettings) {
  platform.now_ = 1000;
  hal::TxRequest main = main_frame(true);
  main.preamble_bytes = 8;
  strobe.start(io_strobe(4), main, 20000);
  run_to_end();
  const auto &sent = chip.transmissions_.back();
  EXPECT_EQ(sent.request.start_us, 20000U);
  EXPECT_EQ(sent.payload, payload);
  EXPECT_EQ(sent.request.freq_hz, CH20);
  EXPECT_EQ(sent.request.preamble_bytes, 8U);
  EXPECT_TRUE(sent.request.then_rx);
}

TEST_F(StrobeTest, StrobeFramesUseTheDefaultPreambleAndNeverReturnToRx) {
  platform.now_ = 1000;
  hal::TxRequest main = main_frame(true);
  main.preamble_bytes = 8;
  strobe.start(io_strobe(4), main, 20000);
  run_to_end();
  for (size_t k = 0; k < 4; k++) {
    EXPECT_EQ(chip.transmissions_[k].request.preamble_bytes, 0U) << k;
    EXPECT_FALSE(chip.transmissions_[k].request.then_rx) << k;
    EXPECT_EQ(chip.transmissions_[k].request.freq_hz, CH20) << k;
  }
}

TEST_F(StrobeTest, TheScheduleHoldsAcrossTheClockWrap) {
  platform.now_ = 0xFFFFFF00U;
  strobe.start(io_strobe(64), main_frame(), std::nullopt);
  run_to_end();
  ASSERT_EQ(chip.transmissions_.size(), 65U);
  for (size_t k = 0; k < 64; k++)
    EXPECT_EQ(counter_of(k), 63 - k) << "slot " << k;
  for (size_t k = 1; k < 65; k++)
    EXPECT_TRUE(is_before(start_of(k - 1), start_of(k))) << k;
}

// === The counter ===

TEST_F(StrobeTest, TheCounterIsBigEndianAtItsOffsetAndLeavesTheOtherBytesAlone) {
  tmpl = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE};
  codec::Strobe s = io_strobe(3);
  s.counter_offset = 1;
  s.counter_width = 3;
  s.counter_adjust = 0;
  s.counter_unit_ns = 1000;  // the counter counts µs to T_main
  platform.now_ = 1000;
  strobe.start(s, main_frame(), 100000);
  const auto &first = chip.transmissions_.at(0);
  ASSERT_EQ(first.payload.size(), 5U);
  EXPECT_EQ(first.payload[0], 0xAA);
  EXPECT_EQ(first.payload[4], 0xEE);
  const uint32_t remaining_us = 100000 - first.request.start_us;
  EXPECT_EQ(first.payload[1] << 16 | first.payload[2] << 8 | first.payload[3], static_cast<int>(remaining_us));
}

TEST_F(StrobeTest, AOneByteCounterKeepsTheLowByteOfWhatDoesNotFit) {
  tmpl = {0x00};
  codec::Strobe s = io_strobe(2);
  s.counter_offset = 0;
  s.counter_width = 1;
  s.counter_adjust = 0;
  s.counter_unit_ns = 1000;
  platform.now_ = 1000;
  strobe.start(s, main_frame(), 100000);
  const uint32_t remaining_us = 100000 - start_of(0);
  EXPECT_EQ(chip.transmissions_.at(0).payload.at(0), remaining_us & 0xFF);
}

// === Late slots ===

/// The delay after which a frame ends that makes the next slot start @p late_us after its plan:
/// the frame ends its airtime after its start, the next slot is due one period of the long train
/// after that start, and a start needs the radio's lead.
uint32_t delay_for_lateness(const hal::RadioInfo &info, double late_us) {
  return static_cast<uint32_t>(std::lround(late_us + period_us() - SLOT_AIR_US - info.tx_lead_us()));
}

TEST_F(StrobeTest, ASlotUpToHalfAPeriodLateStartsAtOnceAndTheCounterShowsIt) {
  platform.now_ = 1000;
  strobe.start(io_strobe(long_count()), main_frame(), 1000 + 1000000);
  for (int k = 0; k < 3; k++)
    finish_frame();
  finish_frame(delay_for_lateness(chip.info(), 0.4 * period_us()));
  ASSERT_EQ(chip.transmissions_.size(), 5U);
  EXPECT_EQ(strobe.late(), 0U);
  EXPECT_NEAR(static_cast<double>(start_of(4) - start_of(3)), 1.4 * period_us(), 3.0);  // late, but sent
  EXPECT_EQ(counter_of(3), long_count() - 1U - 3U);
  EXPECT_EQ(counter_of(4), long_count() - 1U - 4U - 1U);  // the receiver sees one counter value missing
}

/// A two-slot strobe whose times are whole µs (period and gap 400 µs, so half a period is 200 µs)
/// and whose T_main is 100000, started so the first slot is @p late_us late.
void start_with_first_slot_late(StrobeTest &t, uint32_t late_us) {
  codec::Strobe s = t.io_strobe(2);
  s.period_ns = 400000;
  s.main_gap_ns = 400000;
  s.counter_unit_ns = 400000;
  const uint32_t slot0_us = 100000 - 400 - 400;
  t.platform.now_ = slot0_us + late_us - t.chip.info().tx_lead_us();
  t.strobe.start(s, t.main_frame(), 100000);
}

TEST_F(StrobeTest, ASlotExactlyHalfAPeriodLateIsSent) {
  start_with_first_slot_late(*this, 200);
  EXPECT_EQ(strobe.late(), 0U);
  EXPECT_EQ(chip.transmissions_.size(), 1U);
  EXPECT_EQ(chip.transmissions_[0].payload.size(), 3U);  // slot 0, not the main frame
}

TEST_F(StrobeTest, ASlotOneMicrosecondPastHalfAPeriodLateIsSkipped) {
  start_with_first_slot_late(*this, 201);
  EXPECT_EQ(strobe.late(), 1U);
  EXPECT_EQ(start_of(0), 100000 - 400 - 400 + 400U);  // slot 1, at its plan
}

TEST_F(StrobeTest, ASlotMoreThanHalfAPeriodLateIsSkippedAndCounted) {
  platform.now_ = 1000;
  strobe.start(io_strobe(long_count()), main_frame(), 1000 + 1000000);
  for (int k = 0; k < 3; k++)
    finish_frame();
  finish_frame(delay_for_lateness(chip.info(), 0.5 * period_us() + 10));  // just past half a period
  EXPECT_EQ(strobe.late(), 1U);
  EXPECT_EQ(counter_of(3), long_count() - 1U - 3U);
  EXPECT_EQ(counter_of(4), long_count() - 1U - 5U);  // slot 4 never went out; slot 5 was on time
  run_to_end();
  EXPECT_EQ(strobe.sent(), long_count() - 1U);
  EXPECT_EQ(strobe.late(), 1U);
  EXPECT_EQ(chip.transmissions_.size(),
            static_cast<size_t>(long_count()));  // all but one strobe frame, and the main frame
}

TEST_F(StrobeTest, ALongDelaySkipsAllTheSlotsItCoversInOneStep) {
  platform.now_ = 1000;
  strobe.start(io_strobe(long_count()), main_frame(), 1000 + 1000000);
  finish_frame();
  // Slot 1 ends 10 periods and 20 µs after it was due; slots 2..11 are then more than half a period late, and
  // slot 12 is 20 µs late, which its counter does not show.
  finish_frame(delay_for_lateness(chip.info(), 10 * period_us() + 20));
  ASSERT_EQ(chip.transmissions_.size(), 3U);
  EXPECT_EQ(strobe.late(), 10U);
  EXPECT_EQ(counter_of(2), long_count() - 1U - 12U);  // slot 12
}

TEST_F(StrobeTest, SlotsThatHavePassedWhenTheStrobeStartsAreSkippedAndTheMainFrameStillGoesOut) {
  platform.now_ = 5000;
  // T_main 1 ms ahead (the earliest at_time allows) with 8 slots: only the last can still start.
  strobe.start(io_strobe(8), main_frame(), 6000);
  EXPECT_EQ(strobe.late(), 7U);
  // Sent late, but within half a period: the countdown is already past 0 and wraps.
  EXPECT_EQ(counter_of(0), 0xFFFFU);
  EXPECT_EQ(start_of(0), 5000 + chip.info().tx_lead_us());
  finish_frame();
  EXPECT_EQ(start_of(1), 6000U);
  EXPECT_EQ(strobe.sent(), 1U);
}

TEST_F(StrobeTest, WhenTheMainFrameCannotMakeItsTimeItStartsAsSoonAsPossible) {
  platform.now_ = 5000;
  strobe.start(io_strobe(1), main_frame(), 6000);
  finish_frame(3000);  // the strobe frame ended 3 ms late
  EXPECT_EQ(start_of(1), platform.now_ + chip.info().tx_lead_us());
}

// === Clear-channel check ===

TEST_F(StrobeTest, TheChannelCheckGoesWithTheFirstFrameOnly) {
  platform.now_ = 1000;
  hal::TxRequest main = main_frame();
  main.cca = true;
  main.cca_threshold_dbm = -77;
  strobe.start(io_strobe(4), main, 20000);
  run_to_end();
  EXPECT_TRUE(chip.transmissions_[0].request.cca);
  EXPECT_EQ(chip.transmissions_[0].request.cca_threshold_dbm, -77);
  for (size_t i = 1; i < 5; i++)
    EXPECT_FALSE(chip.transmissions_[i].request.cca) << i;
}

TEST_F(StrobeTest, TheChannelCheckGoesWithTheMainFrameWhenEverySlotWasSkipped) {
  platform.now_ = 5000;
  codec::Strobe s = io_strobe(1);
  s.period_ns = 400000;     // half a period is 200 µs
  s.main_gap_ns = 1344000;  // the slot is due at 4656 and starts 404 µs late, at 5060
  hal::TxRequest main = main_frame();
  main.cca = true;
  main.cca_threshold_dbm = -60;
  strobe.start(s, main, 6000);
  EXPECT_EQ(strobe.late(), 1U);
  ASSERT_EQ(chip.transmissions_.size(), 1U);
  EXPECT_EQ(chip.transmissions_[0].payload, payload);  // the main frame is the first sent
  EXPECT_TRUE(chip.transmissions_[0].request.cca);
  EXPECT_EQ(chip.transmissions_[0].request.cca_threshold_dbm, -60);
}

// === Lifetime ===

TEST_F(StrobeTest, TheMainFrameEndsTheStrobe) {
  platform.now_ = 1000;
  strobe.start(io_strobe(1), main_frame(), 20000);
  EXPECT_TRUE(strobe.active());
  EXPECT_EQ(finish_frame(), Strobe::Progress::SLOT_DONE);
  EXPECT_TRUE(strobe.active());
  EXPECT_EQ(finish_frame(), Strobe::Progress::MAIN_DONE);
  EXPECT_FALSE(strobe.active());
}

TEST_F(StrobeTest, CancelForgetsTheRest) {
  platform.now_ = 1000;
  strobe.start(io_strobe(8), main_frame(), 20000);
  strobe.cancel();
  EXPECT_FALSE(strobe.active());
}

TEST_F(StrobeTest, AStartCountsFromZeroAgain) {
  platform.now_ = 1000;
  strobe.start(io_strobe(long_count()), main_frame(), 1000 + 1000000);
  finish_frame(2000);
  EXPECT_GT(strobe.late(), 0U);
  strobe.cancel();
  strobe.start(io_strobe(2), main_frame(), 1000 + 1000000);
  EXPECT_EQ(strobe.late(), 0U);
  EXPECT_EQ(strobe.sent(), 0U);
}

TEST_F(StrobeTest, TheStrobeOwnsCopiesOfTheTemplateAndThePayload) {
  platform.now_ = 1000;
  strobe.start(io_strobe(2), main_frame(), 20000);
  std::fill(tmpl.begin(), tmpl.end(), 0xEE);
  std::fill(payload.begin(), payload.end(), 0xEE);
  run_to_end();
  EXPECT_EQ(chip.transmissions_[0].payload[0], 0);
  EXPECT_EQ(chip.transmissions_[2].payload[0], 1);
}

TEST(RadioInfoLead, IsTheRampUpPlusTheArmMargin) {
  hal::RadioInfo info;
  info.ramp_up_us = 40;
  EXPECT_EQ(info.tx_lead_us(), 40U + hal::TX_ARM_MARGIN_US);
}

}  // namespace
