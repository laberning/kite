/// @file sim_gfsk_radio_test.cpp
/// @brief `sim/sim_gfsk_radio.h`: the SX1262 on a simulated air: the model's descriptor, preamble
/// detection against a radio that listens or tunes in, the sync word, the fixed-length capture and
/// the noise after a short frame, collisions, transmission with its channel check and turnaround.
/// @ingroup kite_tests

#include "sim/sim_gfsk_radio.h"

#include "core/profile_gfsk.h"
#include "hal/core_events.h"
#include "models/sx1262_gfsk.h"
#include "support/io868.h"
#include "support/recording_events.h"

#include <gtest/gtest.h>

#include <vector>

namespace {

using kite::sim::SimAir;
using kite::sim::SimClock;
using kite::sim::SimGfskRadio;
namespace hal = kite::hal;
namespace m = kite::models::sx1262;
namespace gfsk = kite::core::gfsk;

using kite::test::RecordingEvents;
using Events = RecordingEvents;
namespace io868 = kite::test::io868;
using io868::BITRATE;
using io868::CH1;
using io868::CH2;
using io868::CH3;
using io868::RX_CAPTURE_BYTES;
const std::vector<uint8_t> &SYNC = io868::sync_word();

/// The 48 bytes of an io frame: a recognisable ramp.
std::vector<uint8_t> payload48() {
  std::vector<uint8_t> out(RX_CAPTURE_BYTES);
  for (size_t i = 0; i < out.size(); i++)
    out[i] = static_cast<uint8_t>(0xA0 + i);
  return out;
}

/// One radio on a clock and an air, set up as the io 868 MHz co-processor: 38.4 kb/s, sync word 57 FD 99,
/// `rx_capture_bytes` 48, an 8-bit detector.
class SimGfskRadioTest : public ::testing::Test {
 public:
  SimClock clock;
  SimAir air{clock};
  SimGfskRadio radio{clock, air, 1};
  Events events;

  void SetUp() override {
    radio.attach(&events, 1);
    const hal::GfskConfig wanted = io868::modem();
    hal::GfskConfig applied;
    ASSERT_TRUE(radio.check_gfsk(wanted, applied));
    radio.set_gfsk(applied);
    radio.set_tx_power(14);
  }
  /// A frame from a peer.
  void send(uint32_t freq, uint64_t start, uint16_t preamble, const std::vector<uint8_t> &payload = payload48(),
            const std::vector<uint8_t> &sync = SYNC, int8_t level = -60) {
    air.add_frame(SimAir::gfsk_frame(freq, start, BITRATE, preamble, sync, payload, level));
  }
  /// The µs a run of @p bytes bytes takes.
  static uint32_t us(uint32_t bytes) { return gfsk::bytes_us(bytes, BITRATE); }
};

// === It is the model's radio ===

TEST_F(SimGfskRadioTest, AdvertisesTheModelsDescriptor) {
  const hal::RadioInfo expected = m::radio_info();
  EXPECT_EQ(radio.info().caps, expected.caps);
  EXPECT_EQ(radio.info().ramp_up_us, expected.ramp_up_us);
  EXPECT_EQ(radio.info().max_payload_bytes, expected.max_payload_bytes);
  EXPECT_EQ(radio.info().max_preamble_bytes, expected.max_preamble_bytes);
}

TEST_F(SimGfskRadioTest, TheModemParamsAreCheckedAndRoundedByTheModel) {
  hal::GfskConfig wanted;
  wanted.bitrate_bps = BITRATE;
  wanted.rx_bw_hz = 76800;
  hal::GfskConfig applied;
  ASSERT_TRUE(radio.check_gfsk(wanted, applied));
  radio.set_gfsk(applied);
  EXPECT_EQ(applied.rx_bw_hz, 78200U);
  wanted.bitrate_bps = 1000000;
  EXPECT_FALSE(radio.check_gfsk(wanted, applied));
}

TEST_F(SimGfskRadioTest, TxPowerIsClampedToTheChipsRange) {
  EXPECT_EQ(radio.set_tx_power(-40), -9);
  EXPECT_EQ(radio.set_tx_power(100), 22);
  EXPECT_EQ(radio.set_tx_power(10), 10);
}

// === Receiving ===

TEST_F(SimGfskRadioTest, AFrameOnTheListenedFrequencyIsDetectedMatchedAndCaptured) {
  radio.receive(CH2);
  send(CH2, 10000, 8);
  clock.advance_to(100000);
  ASSERT_EQ(events.preambles.size(), 1U);
  EXPECT_EQ(events.preambles[0], 10000U + m::preamble_detect_us(8, BITRATE));  // 8 bits after the frame began
  const uint32_t sync_end = 10000 + us(8 + 3);
  ASSERT_EQ(events.starts.size(), 1U);
  EXPECT_EQ(events.starts[0].first, sync_end);
  EXPECT_EQ(events.starts[0].second,
            gfsk::rx_end_deadline_us(sync_end, RX_CAPTURE_BYTES, BITRATE, m::RX_END_MARGIN_US));
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].t_us, sync_end);
  EXPECT_EQ(events.ends[0].freq_hz, CH2);
  EXPECT_EQ(events.ends[0].bytes, payload48());
  EXPECT_EQ(events.ends[0].rssi_dbm, -60);
  EXPECT_EQ(events.ends[0].fcs, ::bridle::FcsState::NOT_CHECKED);
}

TEST_F(SimGfskRadioTest, TheCaptureEndsRxCaptureBytesAfterTheSyncWordAndNotWhenTheFrameEnds) {
  radio.receive(CH2);
  send(CH2, 10000, 8, std::vector<uint8_t>(10, 0x11));  // a short frame: it ends 38 bytes early
  const uint32_t sync_end = 10000 + us(8 + 3);
  clock.advance_to(sync_end + us(RX_CAPTURE_BYTES) - 1);
  EXPECT_TRUE(events.ends.empty());
  clock.advance_to(sync_end + us(RX_CAPTURE_BYTES));
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].bytes.size(), static_cast<size_t>(RX_CAPTURE_BYTES));
}

TEST_F(SimGfskRadioTest, AFrameShorterThanRxCaptureBytesIsFollowedByDeterministicNoise) {
  radio.receive(CH2);
  const std::vector<uint8_t> payload(12, 0x5A);
  send(CH2, 10000, 8, payload);
  clock.advance_to(100000);
  ASSERT_EQ(events.ends.size(), 1U);
  const auto &bytes = events.ends[0].bytes;
  EXPECT_EQ(std::vector<uint8_t>(bytes.begin(), bytes.begin() + 12), payload);
  EXPECT_NE(std::vector<uint8_t>(bytes.begin() + 12, bytes.end()), std::vector<uint8_t>(RX_CAPTURE_BYTES - 12, 0x5A));
  // The noise is the air's: the same frame id and offsets give the same bytes on a second run.
  SimClock clock2;
  SimAir air2{clock2};
  SimGfskRadio radio2{clock2, air2, 1};
  Events events2;
  radio2.attach(&events2, 1);
  hal::GfskConfig wanted;
  wanted.bitrate_bps = BITRATE;
  std::copy(SYNC.begin(), SYNC.end(), wanted.sync_word);
  wanted.sync_len = 3;
  wanted.rx_capture_bytes = RX_CAPTURE_BYTES;
  hal::GfskConfig applied;
  ASSERT_TRUE(radio2.check_gfsk(wanted, applied));
  radio2.set_gfsk(applied);
  radio2.receive(CH2);
  air2.add_frame(SimAir::gfsk_frame(CH2, 10000, BITRATE, 8, SYNC, payload));
  clock2.advance_to(100000);
  ASSERT_EQ(events2.ends.size(), 1U);
  EXPECT_EQ(events2.ends[0].bytes, bytes);
}

TEST_F(SimGfskRadioTest, AFrameLongerThanRxCaptureBytesIsCutAtRxCaptureBytes) {
  radio.receive(CH2);
  std::vector<uint8_t> long_payload = payload48();
  long_payload.insert(long_payload.end(), 20, 0xEE);
  send(CH2, 10000, 8, long_payload);
  clock.advance_to(100000);
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].bytes, payload48());
}

TEST_F(SimGfskRadioTest, APreambleAloneIsDetectedButNeverMatched) {
  radio.receive(CH2);
  air.add_frame(SimAir::gfsk_frame(CH2, 10000, BITRATE, 480, {}, {}));  // a carrier: 100 ms of preamble
  clock.advance_to(300000);
  EXPECT_EQ(events.preambles.size(), 1U);
  EXPECT_TRUE(events.starts.empty());
  EXPECT_TRUE(events.ends.empty());
}

TEST_F(SimGfskRadioTest, AWrongSyncWordIsNotMatched) {
  radio.receive(CH2);
  send(CH2, 10000, 8, payload48(), {0x57, 0xFD, 0x98});
  clock.advance_to(100000);
  EXPECT_EQ(events.preambles.size(), 1U);  // the preamble was heard
  EXPECT_TRUE(events.starts.empty());
  EXPECT_TRUE(events.ends.empty());
}

TEST_F(SimGfskRadioTest, AFrameAtAnotherBitRateOrFrequencyIsNotHeard) {
  radio.receive(CH2);
  air.add_frame(SimAir::gfsk_frame(CH2, 10000, 19200, 8, SYNC, payload48()));
  send(CH3, 50000, 8);
  clock.advance_to(200000);
  EXPECT_TRUE(events.preambles.empty());
  EXPECT_TRUE(events.ends.empty());
}

TEST_F(SimGfskRadioTest, TuningInDuringThePreambleCatchesTheFrameIfEnoughPreambleIsLeft) {
  send(CH2, 10000, 1024);  // 213 ms of preamble
  clock.advance_to(60000);
  radio.receive(CH2);  // 50 ms into the preamble
  clock.advance_to(400000);
  ASSERT_EQ(events.preambles.size(), 1U);
  EXPECT_EQ(events.preambles[0], 60000U + m::RX_ON_LATENCY_US + m::preamble_detect_us(8, BITRATE));
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].bytes, payload48());
}

TEST_F(SimGfskRadioTest, TuningInAfterThePreambleEndedLosesTheFrame) {
  send(CH2, 10000, 8);  // the preamble ends at 11666
  clock.advance_to(11500);
  radio.receive(CH2);  // listening from 11600: no whole detector length of preamble is left
  clock.advance_to(100000);
  EXPECT_TRUE(events.preambles.empty());
  EXPECT_TRUE(events.starts.empty());
  EXPECT_TRUE(events.ends.empty());
}

TEST_F(SimGfskRadioTest, TuningInAfterTheSyncWordLosesTheFrame) {
  send(CH2, 10000, 8);
  clock.advance_to(10000 + us(8 + 3) + 100);
  radio.receive(CH2);
  clock.advance_to(100000);
  EXPECT_TRUE(events.ends.empty());
}

TEST_F(SimGfskRadioTest, HoppingAwayDuringThePreambleLosesTheFrame) {
  radio.receive(CH2);
  send(CH2, 10000, 1024);
  clock.advance_to(60000);
  EXPECT_EQ(events.preambles.size(), 1U);
  radio.receive(CH3);  // the scan moved on
  clock.advance_to(400000);
  EXPECT_TRUE(events.starts.empty());
  EXPECT_TRUE(events.ends.empty());
}

TEST_F(SimGfskRadioTest, HoppingAwayBeforeTheDetectorFiresCancelsTheDetection) {
  radio.receive(CH2);
  send(CH2, 10000, 1024);
  clock.advance_to(10100);  // the 8-bit detector needs 208 µs
  radio.receive(CH3);
  clock.advance_to(400000);
  EXPECT_TRUE(events.preambles.empty());
}

TEST_F(SimGfskRadioTest, ADetectorLongerThanTheRemainingPreambleNeverFires) {
  hal::GfskConfig wanted;
  wanted.bitrate_bps = BITRATE;
  std::copy(SYNC.begin(), SYNC.end(), wanted.sync_word);
  wanted.sync_len = 3;
  wanted.rx_capture_bytes = RX_CAPTURE_BYTES;
  wanted.preamble_detect_bits = 24;  // 625 µs of preamble; the frame has 8 bytes (1667 µs): fine
  hal::GfskConfig applied;
  ASSERT_TRUE(radio.check_gfsk(wanted, applied));
  radio.set_gfsk(applied);
  radio.receive(CH2);
  send(CH2, 10000, 2);  // 417 µs of preamble: shorter than the detector
  clock.advance_to(100000);
  EXPECT_TRUE(events.preambles.empty());
  send(CH2, 110000, 8);
  clock.advance_to(200000);
  EXPECT_EQ(events.preambles.size(), 1U);
}

TEST_F(SimGfskRadioTest, ADetectedPreambleThatEndsWithoutASyncWordLeavesTheDetectorFreeForTheNextFrame) {
  radio.receive(CH2);
  air.add_frame(SimAir::gfsk_frame(CH2, 10000, BITRATE, 40, {}, {}));  // 8.3 ms of preamble
  send(CH2, 30000, 8);
  clock.advance_to(200000);
  EXPECT_EQ(events.preambles.size(), 2U);
  EXPECT_EQ(events.ends.size(), 1U);
}

TEST_F(SimGfskRadioTest, AnOverlappingFrameGarblesTheCapture) {
  radio.receive(CH2);
  send(CH2, 10000, 8);
  send(CH2, 10500, 8, payload48(), SYNC, -80);  // a second frame on the same frequency
  clock.advance_to(100000);
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_NE(events.ends[0].bytes, payload48());
  EXPECT_EQ(events.ends[0].bytes[0], static_cast<uint8_t>(payload48()[0] ^ 0xFF));
}

TEST_F(SimGfskRadioTest, ANewReceiveAbandonsAFrameBeingCaptured) {
  radio.receive(CH2);
  send(CH2, 10000, 8);
  clock.advance_to(10000 + us(8 + 3) + 1000);
  EXPECT_EQ(events.starts.size(), 1U);
  radio.receive(CH2);
  clock.advance_to(100000);
  EXPECT_TRUE(events.ends.empty());
}

TEST_F(SimGfskRadioTest, IdleStopsListening) {
  radio.receive(CH2);
  radio.idle();
  send(CH2, 10000, 8);
  clock.advance_to(100000);
  EXPECT_TRUE(events.preambles.empty());
  radio.request_rssi();
  clock.advance_to(200000);
  EXPECT_TRUE(events.readings.empty());  // idle: nothing to read
}

TEST_F(SimGfskRadioTest, ARssiRequestIsAnsweredAfterTheStartUpAndTheSettleWithTheEnergyOnTheFrequency) {
  send(CH2, 10000, 480, {}, {}, -55);
  radio.receive(CH2);
  radio.request_rssi();
  clock.advance_to(m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US - 1);
  EXPECT_TRUE(events.readings.empty());
  clock.advance_to(m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US);
  EXPECT_EQ(events.readings, std::vector<int8_t>{SimAir::NOISE_FLOOR_DBM});
  clock.advance_to(20000);
  radio.request_rssi();  // long since listening: answered inside the call, with the level of now
  EXPECT_EQ(events.readings, (std::vector<int8_t>{SimAir::NOISE_FLOOR_DBM, -55}));
}

TEST_F(SimGfskRadioTest, ARssiRequestRightAfterARetuneWaitsAndReadsTheNewFrequency) {
  send(CH3, 10000, 480, {}, {}, -55);
  radio.receive(CH2);
  clock.advance_to(20000);
  radio.receive(CH3);
  radio.request_rssi();
  clock.advance_to(20000 + m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US - 1);
  EXPECT_TRUE(events.readings.empty());
  clock.advance_to(20000 + m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US);
  EXPECT_EQ(events.readings, std::vector<int8_t>{-55});
}

TEST_F(SimGfskRadioTest, ADeviceResetForgetsTheModemParams) {
  radio.reset();
  radio.attach(&events, 1);
  radio.receive(CH2);
  send(CH2, 10000, 8);
  clock.advance_to(100000);
  EXPECT_TRUE(events.preambles.empty());  // no bit rate set: nothing can be demodulated
}

// === Transmitting ===

hal::TxRequest request(const std::vector<uint8_t> &payload, uint16_t preamble, uint32_t start_us) {
  hal::TxRequest tx;
  tx.freq_hz = CH2;
  tx.psdu = payload.data();
  tx.len = static_cast<uint8_t>(payload.size());
  tx.preamble_bytes = preamble;
  tx.start_us = start_us;
  return tx;
}

TEST_F(SimGfskRadioTest, ATransmissionPutsPreambleSyncWordAndPayloadOnTheAir) {
  const std::vector<uint8_t> payload{0xA0, 0xF0, 0x2A};
  radio.transmit(request(payload, 1024, 1000));
  clock.advance_to(400000);
  ASSERT_EQ(air.device_frames().size(), 1U);
  const SimAir::Frame &f = air.device_frames()[0];
  EXPECT_EQ(f.profile, SimAir::Profile::GFSK);
  EXPECT_EQ(f.freq_hz, CH2);
  EXPECT_EQ(f.start_us, 1000U);
  EXPECT_EQ(f.preamble_bytes, 1024);
  EXPECT_EQ(f.sync, SYNC);
  EXPECT_EQ(f.psdu, payload);
  EXPECT_EQ(f.bitrate_bps, BITRATE);
  EXPECT_EQ(f.sync_us, 1000U + us(1024 + 3));
  EXPECT_EQ(f.end_us, 1000U + us(1024 + 3 + 3));
  ASSERT_EQ(events.done.size(), 1U);
  EXPECT_EQ(events.done[0], (std::pair<uint32_t, uint32_t>{1000, static_cast<uint32_t>(f.end_us)}));
}

TEST_F(SimGfskRadioTest, ATxEndsAnyReceptionAndWithoutThenRxTheRadioIdles) {
  radio.receive(CH2);
  send(CH2, 10000, 1024);
  clock.advance_to(20000);
  const std::vector<uint8_t> payload{1, 2, 3};
  radio.transmit(request(payload, 8, 21000));
  clock.advance_to(400000);
  EXPECT_TRUE(events.ends.empty());  // the frame being received was abandoned
  radio.request_rssi();
  clock.advance_to(500000);
  EXPECT_TRUE(events.readings.empty());  // idle: nothing to read
}

TEST_F(SimGfskRadioTest, ThenRxListensAgainAfterThePostTxSettle) {
  const std::vector<uint8_t> payload{1, 2, 3};
  hal::TxRequest tx = request(payload, 8, 1000);
  tx.then_rx = true;
  radio.transmit(tx);
  clock.advance_to(1000 + us(8 + 3 + 3) + 1);
  ASSERT_EQ(events.done.size(), 1U);
  const uint32_t end = events.done[0].second;
  // A reply that starts before the settle is over is missed, one after it is heard.
  send(CH2, end + 100, 8);
  send(CH2, end + m::POST_TX_SETTLE_US + 100, 8);
  clock.advance_to(end + 200000);
  EXPECT_EQ(events.preambles.size(), 1U);
  EXPECT_EQ(events.ends.size(), 1U);
}

TEST_F(SimGfskRadioTest, TheChannelCheckSeesACarrierAndSendsNothing) {
  air.add_frame(SimAir::gfsk_frame(CH2, 0, BITRATE, 480, {}, {}, -60));  // 100 ms carrier
  const std::vector<uint8_t> payload{1, 2, 3};
  hal::TxRequest tx = request(payload, 8, 320);
  tx.cca = true;
  tx.cca_threshold_dbm = -90;
  clock.advance_to(1000);
  tx.start_us = 1320;
  radio.transmit(tx);
  clock.advance_to(50000);
  ASSERT_EQ(events.busy.size(), 1U);
  EXPECT_EQ(events.busy[0], -60);
  EXPECT_TRUE(air.device_frames().empty());
  EXPECT_TRUE(events.done.empty());
}

TEST_F(SimGfskRadioTest, TheChannelCheckOnAQuietChannelDelaysTheStartByTheSettleAndTheRamp) {
  const std::vector<uint8_t> payload{1, 2, 3};
  hal::TxRequest tx = request(payload, 8, 320);  // what the core asks for: now + tx_lead
  tx.cca = true;
  tx.cca_threshold_dbm = -90;
  radio.transmit(tx);
  clock.advance_to(100000);
  ASSERT_EQ(air.device_frames().size(), 1U);
  // The reading comes after the settle, and the PA needs its ramp after it: inside the spec's 1 ms.
  const uint64_t start = air.device_frames()[0].start_us;
  EXPECT_EQ(start, static_cast<uint64_t>(m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US + m::RAMP_UP_US));
  EXPECT_LE(start, 1000U);
  EXPECT_EQ(events.done[0].first, start);  // tx_done reports the actual start
}

TEST_F(SimGfskRadioTest, ALateStartIsNow) {
  clock.advance_to(5000);
  const std::vector<uint8_t> payload{1};
  radio.transmit(request(payload, 8, 100));  // the start has passed
  clock.advance_to(20000);
  ASSERT_EQ(air.device_frames().size(), 1U);
  EXPECT_EQ(air.device_frames()[0].start_us, 5000U);
}

}  // namespace
