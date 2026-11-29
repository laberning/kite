/// @file sim_radio_test.cpp
/// @brief `sim/sim_radio.h` on a SimAir, hand-computed: which frames a radio receives and which it
/// loses (hopping away, tuning in late, a wrong SFD, a collision), the hardware FCS, truncation,
/// the timing of its own frames, and the clear-channel check.
/// @ingroup kite_tests

#include "sim/sim_radio.h"

#include "core/profile_802154.h"

#include "hal/core_events.h"
#include "models/nrf52840_802154.h"
#include "support/recording_events.h"

#include <gtest/gtest.h>

#include <vector>

namespace {

using kite::sim::SimAir;
using kite::sim::SimClock;
using kite::sim::SimRadio;
namespace hal = kite::hal;

constexpr uint32_t CH20 = 2450000000U;
constexpr uint32_t CH25 = 2475000000U;
constexpr uint8_t IO_SFD = 0x56;

using kite::test::RecordingEvents;
using Events = RecordingEvents;

const std::vector<uint8_t> PSDU14{0x01, 0x69, 0x6F, 0x0A, 0x00, 0xFE, 0xDC, 0xBA, 0x12, 0x34, 0x56, 0x00, 0x01, 0x03};

/// One radio, at SFD 0x56, on a clock and an air.
class SimRadioTest : public ::testing::Test {
 public:
  SimClock clock;
  SimAir air{clock};
  SimRadio radio{clock, air, 0};
  Events events;

  void SetUp() override {
    radio.attach(&events, 0);
    radio.set_sfd(IO_SFD);
    radio.set_tx_power(8);
  }
  /// A frame from a peer, at SFD 0x56 unless told otherwise.
  void send(uint32_t freq, uint64_t start, bool fcs_bad = false, uint8_t sfd = IO_SFD, int8_t level = -60) {
    air.add_frame(SimAir::peer_frame(freq, start, PSDU14, fcs_bad, sfd, level));
  }
  uint32_t ramp() const { return radio.info().ramp_up_us; }
  /// From a receiver starting to listen to a reading that is trusted (the model's RSSI settle on top of the ramp-up).
  uint32_t settled() const { return ramp() + ::kite::models::nrf52840::RSSI_SETTLE_US; }
};

// === It is the model's radio ===

TEST_F(SimRadioTest, AdvertisesTheModelsDescriptor) {
  const hal::RadioInfo expected = kite::models::nrf52840::radio_info();
  EXPECT_EQ(radio.info().ramp_up_us, expected.ramp_up_us);
  EXPECT_EQ(radio.info().caps, expected.caps);
  EXPECT_EQ(radio.info().strobe_jitter_us, expected.strobe_jitter_us);
  EXPECT_EQ(radio.info().strobe_min_gap_us, expected.strobe_min_gap_us);
}

TEST_F(SimRadioTest, TxPowerIsRoundedDownToAStepAndEchoed) {
  EXPECT_EQ(radio.set_tx_power(1), 0);  // the steps are ... +2, 0, -4 ...
  EXPECT_EQ(radio.set_tx_power(100), 8);
  EXPECT_EQ(radio.set_tx_power(-100), -40);
}

// === Receiving ===

TEST_F(SimRadioTest, AFrameOnTheListenedFrequencyIsReceived) {
  radio.receive(CH20);
  send(CH20, 1000);  // sync 1160, end 1704
  clock.advance_to(5000);
  ASSERT_EQ(events.starts.size(), 1U);
  EXPECT_EQ(events.starts[0].first, 1160U);  // the SFD's end
  EXPECT_EQ(events.starts[0].second,
            kite::core::ieee802154::rx_end_deadline_us(1160, 16));  // the PHR: 14 bytes and the FCS
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].t_us, 1160U);
  EXPECT_EQ(events.ends[0].freq_hz, CH20);
  EXPECT_EQ(events.ends[0].rssi_dbm, -60);
  EXPECT_EQ(events.ends[0].fcs, ::bridle::FcsState::OK);
  EXPECT_EQ(events.ends[0].bytes, SimAir::with_fcs(PSDU14));
}

TEST_F(SimRadioTest, TheFrameStartComesAtTheSfdAndTheEndAtTheLastBit) {
  radio.receive(CH20);
  send(CH20, 1000);
  clock.advance_to(1159);
  EXPECT_TRUE(events.starts.empty());
  clock.advance_to(1160);
  EXPECT_EQ(events.starts.size(), 1U);
  clock.advance_to(1703);
  EXPECT_TRUE(events.ends.empty());
  clock.advance_to(1704);
  EXPECT_EQ(events.ends.size(), 1U);
}

TEST_F(SimRadioTest, ARadioThatHopsAwayMidFrameLosesIt) {
  radio.receive(CH20);
  send(CH20, 1000);
  clock.advance_to(1400);
  radio.receive(CH25);
  clock.advance_to(5000);
  EXPECT_EQ(events.starts.size(), 1U);  // it had started
  EXPECT_TRUE(events.ends.empty());     // and never ends
}

TEST_F(SimRadioTest, IdleMidFrameLosesItToo) {
  radio.receive(CH20);
  send(CH20, 1000);
  clock.advance_to(1400);
  radio.idle();
  clock.advance_to(5000);
  EXPECT_TRUE(events.ends.empty());
}

TEST_F(SimRadioTest, TuningInAfterTheSfdMissesTheFrame) {
  send(CH20, 1000);
  clock.advance_to(1161);
  radio.receive(CH20);  // one µs after the SFD ended
  clock.advance_to(5000);
  EXPECT_TRUE(events.starts.empty());
  EXPECT_TRUE(events.ends.empty());
}

TEST_F(SimRadioTest, TuningInDuringThePreambleInTimeToSyncCatchesTheFrame) {
  send(CH20, 1000);  // the SFD ends at 1160
  clock.advance_to(1160 - ::kite::models::nrf52840::RX_SYNC_LEAD_US - ramp());
  radio.receive(CH20);  // listening for exactly the lead the chip needs before the SFD ends
  clock.advance_to(5000);
  EXPECT_EQ(events.ends.size(), 1U);
}

TEST_F(SimRadioTest, TuningInOneMicrosecondTooLateToSyncMissesTheFrame) {
  send(CH20, 1000);
  clock.advance_to(1160 - ::kite::models::nrf52840::RX_SYNC_LEAD_US - ramp() + 1);
  radio.receive(CH20);
  clock.advance_to(5000);
  EXPECT_TRUE(events.ends.empty());
}

TEST_F(SimRadioTest, AFrameOnAnotherFrequencyIsNotSeen) {
  radio.receive(CH20);
  send(CH25, 1000);
  clock.advance_to(5000);
  EXPECT_TRUE(events.starts.empty());
}

TEST_F(SimRadioTest, AFrameWithAnotherSfdIsNotReceivedAndOneWithTheRightSfdIs) {
  radio.receive(CH20);
  send(CH20, 1000, false, 0xA7);
  send(CH20, 3000, false, IO_SFD);
  clock.advance_to(10000);
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].t_us, 3160U);
  EXPECT_EQ(events.starts.size(), 1U);
}

TEST_F(SimRadioTest, ABadFcsIsDeliveredAndReportedBad) {
  radio.receive(CH20);
  send(CH20, 1000, true);
  clock.advance_to(5000);
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].fcs, ::bridle::FcsState::BAD);
  EXPECT_EQ(events.ends[0].bytes.size(), 16U);
}

TEST_F(SimRadioTest, OverlappingFramesCollideTheFirstArrivesGarbledAndTheSecondIsNotSeen) {
  radio.receive(CH20);
  send(CH20, 1000);  // ends 1704
  send(CH20, 1200);  // its SFD ends at 1360, inside the first frame
  clock.advance_to(10000);
  EXPECT_EQ(events.starts.size(), 1U);  // locked onto the first only
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].fcs, ::bridle::FcsState::BAD);
}

TEST_F(SimRadioTest, ALaterFrameIsReceivedNormallyAfterACollision) {
  radio.receive(CH20);
  send(CH20, 1000);
  send(CH20, 1200);
  send(CH20, 5000);
  clock.advance_to(10000);
  ASSERT_EQ(events.ends.size(), 2U);
  EXPECT_EQ(events.ends[1].fcs, ::bridle::FcsState::OK);
}

TEST_F(SimRadioTest, ATruncatedFrameStartsButNeverEnds) {
  radio.receive(CH20);
  SimAir::Frame f = SimAir::peer_frame(CH20, 1000, PSDU14);
  f.announced_len = 40;  // the PHR promises more than went out
  air.add_frame(f);
  clock.advance_to(10000);
  ASSERT_EQ(events.starts.size(), 1U);
  EXPECT_EQ(events.starts[0].second, kite::core::ieee802154::rx_end_deadline_us(1160, 40));
  EXPECT_TRUE(events.ends.empty());
}

TEST_F(SimRadioTest, TheFrameStartCarriesTheLengthTheFrameAnnounces) {
  radio.receive(CH20);
  send(CH20, 1000);  // a 14-byte payload and its FCS
  SimAir::Frame f = SimAir::peer_frame(CH20, 5000, PSDU14);
  f.announced_len = 40;  // the PHR, not the bytes that went out
  air.add_frame(f);
  clock.advance_to(20000);
  ASSERT_EQ(events.start_lengths.size(), 2U);
  EXPECT_EQ(events.start_lengths[0], PSDU14.size() + kite::core::ieee802154::FCS_LEN);
  EXPECT_EQ(events.start_lengths[1], 40);
}

TEST_F(SimRadioTest, AFrameEndingLeavesTheRadioListeningForTheNext) {
  radio.receive(CH20);
  send(CH20, 1000);
  send(CH20, 2000);
  clock.advance_to(10000);
  EXPECT_EQ(events.ends.size(), 2U);
}

TEST_F(SimRadioTest, AnIdleRadioReceivesNothing) {
  send(CH20, 1000);
  clock.advance_to(5000);
  EXPECT_TRUE(events.starts.empty());
}

TEST_F(SimRadioTest, ARssiRequestIsAnsweredWhenTheReceiverListensWithTheEnergyOnTheFrequency) {
  radio.receive(CH20);
  radio.request_rssi();
  EXPECT_TRUE(events.readings.empty()) << "the receiver is still ramping up";
  clock.advance_to(settled() - 1);
  EXPECT_TRUE(events.readings.empty());
  clock.advance_to(settled());
  EXPECT_EQ(events.readings, std::vector<int8_t>{SimAir::NOISE_FLOOR_DBM});
  send(CH20, 1000, false, IO_SFD, -48);
  clock.advance_to(1300);
  radio.request_rssi();  // long since listening: answered inside the call
  EXPECT_EQ(events.readings, (std::vector<int8_t>{SimAir::NOISE_FLOOR_DBM, -48}));
}

TEST_F(SimRadioTest, ARssiRequestAfterARetuneReadsTheNewFrequencyNotTheOldOne) {
  send(CH25, 1300 + settled() - 100, false, IO_SFD, -48);  // on the air when the retuned receiver is trusted
  send(CH20, 1000, false, IO_SFD, -80);
  radio.receive(CH20);
  clock.advance_to(1300);
  radio.receive(CH25);  // a retune: the reading must wait for the new frequency
  radio.request_rssi();
  EXPECT_TRUE(events.readings.empty());
  clock.advance_to(1300 + settled());
  EXPECT_EQ(events.readings, std::vector<int8_t>{-48});
}

TEST_F(SimRadioTest, ARetuneWhileARequestIsOpenMovesTheReadingToTheNewFrequency) {
  send(CH25, 1300 + ramp() / 2 + settled() - 100, false, IO_SFD, -48);
  radio.receive(CH20);
  clock.advance_to(1300);
  radio.receive(CH20);
  radio.request_rssi();
  clock.advance_to(1300 + ramp() / 2);
  radio.receive(CH25);  // a scan hop before the first retune settled
  clock.advance_to(1300 + ramp() / 2 + settled());
  EXPECT_EQ(events.readings, std::vector<int8_t>{-48});
}

TEST_F(SimRadioTest, ARssiRequestAfterASendWithThenRxWaitsForTheReceiver) {
  send(CH20, 704 + settled() - 100, false, IO_SFD, -48);  // on the air when the receiver is trusted again
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 0;
  request.then_rx = true;
  radio.transmit(request);
  clock.advance_to(704);  // the frame ends: the receiver comes up
  radio.request_rssi();
  EXPECT_TRUE(events.readings.empty());
  clock.advance_to(704 + settled());
  EXPECT_EQ(events.readings, std::vector<int8_t>{-48});
}

TEST_F(SimRadioTest, IdleCancelsAnOpenRssiRequest) {
  radio.receive(CH20);
  radio.request_rssi();
  radio.idle();
  clock.advance_to(10000);
  EXPECT_TRUE(events.readings.empty());
  radio.receive(CH20);  // a later receiver does not answer the dropped request: the core asks anew
  clock.advance_to(20000);
  EXPECT_TRUE(events.readings.empty());
}

TEST_F(SimRadioTest, ATransmissionDropsAnOpenRssiRequest) {
  radio.receive(CH20);
  radio.request_rssi();
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 0;
  radio.transmit(request);
  clock.advance_to(10000);
  radio.receive(CH20);
  clock.advance_to(20000);
  EXPECT_TRUE(events.readings.empty()) << "the request ended with the receiver it was asked of";
}

TEST_F(SimRadioTest, ResetReturnsTheRadioToItsPowerUpState) {
  radio.receive(CH20);
  radio.set_tx_power(8);
  send(CH20, 1000);
  clock.advance_to(1300);  // a frame is being received
  radio.reset();
  clock.advance_to(5000);
  EXPECT_TRUE(events.ends.empty());  // the frame in progress is gone with the core
  // The standard SFD is back, and the core attaches again: a frame with 0xA7 is now the one it hears.
  Events after;
  radio.attach(&after, 0);
  radio.receive(CH20);
  send(CH20, 6000, false, IO_SFD);
  send(CH20, 8000, false, 0xA7);
  clock.advance_to(12000);
  ASSERT_EQ(after.ends.size(), 1U);
  EXPECT_EQ(after.ends[0].t_us, 8160U);
}

// === Transmitting ===

TEST_F(SimRadioTest, ATransmissionStartsWhenAskedAndPutsTheFrameOnTheAirWithItsFcs) {
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 500;
  radio.transmit(request);
  clock.advance_to(5000);
  ASSERT_EQ(air.device_frames().size(), 1U);
  const auto &f = air.device_frames()[0];
  EXPECT_EQ(f.start_us, 500U);
  EXPECT_EQ(f.sync_us, 660U);
  EXPECT_EQ(f.end_us, 1204U);  // 704 µs of air for 14 bytes, like the scenarios
  EXPECT_EQ(f.psdu, SimAir::with_fcs(PSDU14));
  EXPECT_EQ(f.sfd, IO_SFD);
  ASSERT_EQ(events.done.size(), 1U);
  EXPECT_EQ(events.done[0], (std::pair<uint32_t, uint32_t>{500, 1204}));
}

TEST_F(SimRadioTest, TheDevelopmentFcsParamSpoilsTheNextFrameOnly) {
  radio.set_test_fcs_xor(0xFFFF);
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 500;
  radio.transmit(request);
  clock.advance_to(3000);  // the first frame is out
  request.start_us = 5000;
  radio.transmit(request);
  clock.advance_to(20000);
  ASSERT_EQ(air.device_frames().size(), 2U);
  EXPECT_FALSE(SimAir::fcs_ok(air.device_frames()[0].psdu));
  EXPECT_TRUE(SimAir::fcs_ok(air.device_frames()[1].psdu));
}

TEST_F(SimRadioTest, TheSourceBufferMayGoAfterTransmitReturns) {
  std::vector<uint8_t> buffer = PSDU14;
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = buffer.data();
  request.len = buffer.size();
  request.start_us = 500;
  radio.transmit(request);
  std::fill(buffer.begin(), buffer.end(), 0xEE);
  clock.advance_to(5000);
  EXPECT_EQ(air.device_frames().at(0).psdu, SimAir::with_fcs(PSDU14));
}

TEST_F(SimRadioTest, AStartThatHasPassedIsSentAtOnce) {
  clock.advance_to(2000);
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 100;
  radio.transmit(request);
  clock.advance_to(5000);
  EXPECT_EQ(air.device_frames().at(0).start_us, 2000U);
}

TEST_F(SimRadioTest, TheStartIsMeasuredOnTheWrappingClock) {
  clock.advance_to(0xFFFFFF00ULL);
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 0x100;  // 512 µs ahead
  radio.transmit(request);
  clock.advance(1000);
  EXPECT_EQ(air.device_frames().at(0).start_us, 0xFFFFFF00ULL + 512);
}

TEST_F(SimRadioTest, ALongPreambleMovesTheSfdAndTheEnd) {
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 0;
  request.preamble_bytes = 8;
  radio.transmit(request);
  clock.advance_to(5000);
  const auto &f = air.device_frames().at(0);
  EXPECT_EQ(f.sync_us, (8U + 1U) * 32);
  EXPECT_EQ(f.end_us, f.sync_us + 17 * 32);
}

TEST_F(SimRadioTest, ThenRxListensAgainAfterTheRampUpAndWithoutItTheRadioIdles) {
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 0;
  request.then_rx = true;
  radio.transmit(request);
  clock.advance_to(704);  // the frame ends
  // The earliest frame that is heard: the receiver is up 40 µs after its own frame ended, and needs the sync lead
  // before the SFD of the frame ends (160 µs after the frame starts).
  send(CH20, 704 + ramp() + ::kite::models::nrf52840::RX_SYNC_LEAD_US - 160);
  clock.advance_to(5000);
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].fcs, ::bridle::FcsState::OK);

  SimClock clock2;
  SimAir air2(clock2);
  SimRadio radio2(clock2, air2, 0);
  Events events2;
  radio2.attach(&events2, 0);
  request.then_rx = false;
  radio2.transmit(request);
  clock2.advance_to(704);
  radio2.request_rssi();
  clock2.advance_to(5000);
  EXPECT_TRUE(events2.readings.empty());  // idle: nothing to read
}

TEST_F(SimRadioTest, ARadioDoesNotHearItsOwnTransmissionButAnotherDoes) {
  SimRadio other(clock, air, 1);
  Events other_events;
  other.attach(&other_events, 0);
  other.set_sfd(IO_SFD);
  other.receive(CH20);
  radio.receive(CH20);
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 1000;
  radio.transmit(request);
  clock.advance_to(5000);
  EXPECT_TRUE(events.ends.empty());
  ASSERT_EQ(other_events.ends.size(), 1U);
  EXPECT_EQ(other_events.ends[0].fcs, ::bridle::FcsState::OK);
  EXPECT_EQ(other_events.ends[0].bytes, SimAir::with_fcs(PSDU14));
}

TEST_F(SimRadioTest, TransmittingEndsAReceptionInProgress) {
  radio.receive(CH20);
  send(CH20, 1000);
  clock.advance_to(1400);
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 1600;
  radio.transmit(request);
  clock.advance_to(10000);
  EXPECT_TRUE(events.ends.empty());  // the frame in progress is lost
  EXPECT_EQ(events.done.size(), 1U);
}

TEST_F(SimRadioTest, ReceiveWhileAFrameIsGoingOutCancelsItsCompletion) {
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 0;
  radio.transmit(request);
  clock.advance_to(300);
  radio.receive(CH20);
  clock.advance_to(5000);
  EXPECT_TRUE(events.done.empty());
}

// === The clear-channel check ===

TEST_F(SimRadioTest, ABusyChannelStopsTheTransmissionAndReportsTheLevel) {
  send(CH20, 0, false, IO_SFD, -40);  // on the air until 704
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 300;
  request.cca = true;
  request.cca_threshold_dbm = -70;
  radio.transmit(request);
  clock.advance_to(5000);
  ASSERT_EQ(events.busy.size(), 1U);
  EXPECT_EQ(events.busy[0], -40);
  EXPECT_TRUE(air.device_frames().empty());
  EXPECT_TRUE(events.done.empty());
}

TEST_F(SimRadioTest, AQuietChannelLetsTheFrameGoOut) {
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 300;
  request.cca = true;
  request.cca_threshold_dbm = -70;
  radio.transmit(request);
  clock.advance_to(5000);
  EXPECT_TRUE(events.busy.empty());
  EXPECT_EQ(events.done.size(), 1U);
}

TEST_F(SimRadioTest, TheLevelAtTheThresholdCountsAsBusy) {
  send(CH20, 0, false, IO_SFD, -70);
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 300;
  request.cca = true;
  request.cca_threshold_dbm = -70;
  radio.transmit(request);
  clock.advance_to(5000);
  EXPECT_EQ(events.busy.size(), 1U);
}

TEST_F(SimRadioTest, TheCheckMeasuresTheTxFrequencyNotTheOneItWasListeningOn) {
  radio.receive(CH20);
  send(CH20, 0, false, IO_SFD, -40);  // busy where it listens
  hal::TxRequest request;
  request.freq_hz = CH25;  // quiet where it sends
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 300;
  request.cca = true;
  request.cca_threshold_dbm = -70;
  radio.transmit(request);
  clock.advance_to(5000);
  EXPECT_TRUE(events.busy.empty());
  EXPECT_EQ(events.done.size(), 1U);
}

TEST_F(SimRadioTest, TheCheckLooksAtTheWindowBeforeTheStartNotWhenTheCommandCame) {
  // Busy until 704; the frame is to start at 1800, so the window (from 1800 - ramp-up - 768 to
  // 1800 - ramp-up) begins after it and finds the channel quiet.
  send(CH20, 0, false, IO_SFD, -40);
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 1800;
  request.cca = true;
  request.cca_threshold_dbm = -70;
  radio.transmit(request);
  clock.advance_to(5000);
  EXPECT_TRUE(events.busy.empty());
  ASSERT_EQ(air.device_frames().size(), 1U);
  EXPECT_EQ(air.device_frames()[0].start_us, 1800U);
}

TEST_F(SimRadioTest, AFrameThatEndsInsideTheWindowMakesTheChannelBusy) {
  // On the air until 704, inside the window that ends at 1000 - ramp-up and begins 768 us before:
  // a single reading at its end would find the channel quiet.
  send(CH20, 0, false, IO_SFD, -40);
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 1000;
  request.cca = true;
  request.cca_threshold_dbm = -70;
  radio.transmit(request);
  clock.advance_to(5000);
  ASSERT_EQ(events.busy.size(), 1U);
  EXPECT_EQ(events.busy[0], -40);
  EXPECT_TRUE(air.device_frames().empty());
}

TEST_F(SimRadioTest, AClearCheckStartsTheFrameNoSoonerThanTheWholeLeadAfterTheCommand) {
  hal::TxRequest request;
  request.freq_hz = CH20;
  request.psdu = PSDU14.data();
  request.len = PSDU14.size();
  request.start_us = 0;  // as early as possible
  request.cca = true;
  request.cca_threshold_dbm = -70;
  radio.transmit(request);
  clock.advance_to(5000);
  ASSERT_EQ(air.device_frames().size(), 1U);
  EXPECT_EQ(air.device_frames()[0].start_us, static_cast<uint64_t>(kite::models::nrf52840::CCA_LEAD_US));
}

// A foreign train of 352 us frames every 1000 us leaves a gap of 648 us. Whatever the phase of the
// command, the check's 768 us window overlaps a frame, so no transmission with `cca` gets out.
TEST_F(SimRadioTest, EveryCheckInAForeignOneMillisecondTrainFindsTheChannelBusy) {
  constexpr uint64_t FRAME_US = 352;
  constexpr uint64_t PERIOD_US = 1000;
  constexpr uint32_t TRAIN_FRAMES = 40;
  std::vector<uint8_t> psdu;
  while (kite::core::ieee802154::tx_airtime_us(psdu.size()) < FRAME_US)
    psdu.push_back(0x55);
  ASSERT_EQ(kite::core::ieee802154::tx_airtime_us(psdu.size()), FRAME_US);
  for (uint32_t i = 0; i < TRAIN_FRAMES; ++i)
    air.add_frame(SimAir::peer_frame(CH20, 1000 + i * PERIOD_US, psdu, false, IO_SFD, -50));
  constexpr uint32_t PHASES = 25;
  for (uint32_t i = 0; i < PHASES; ++i) {
    // A start time that moves through every phase of the train (a prime step, so the phases differ).
    const uint32_t start = 3000 + i * 997 + i * 41;
    events.busy.clear();
    hal::TxRequest request;
    request.freq_hz = CH20;
    request.psdu = PSDU14.data();
    request.len = PSDU14.size();
    request.start_us = start;
    request.cca = true;
    request.cca_threshold_dbm = -70;
    radio.transmit(request);
    clock.advance_to(start + 2000);
    ASSERT_EQ(events.busy.size(), 1U) << "start " << start;
    EXPECT_EQ(events.busy[0], -50);
  }
  EXPECT_TRUE(air.device_frames().empty());
}

}  // namespace
