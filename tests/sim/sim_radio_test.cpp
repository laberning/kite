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
};

// === It is the model's radio ===

TEST_F(SimRadioTest, AdvertisesTheModelsDescriptor) {
  const hal::RadioInfo expected = kite::models::nrf52840::radio_info();
  EXPECT_EQ(radio.info().ramp_up_us, expected.ramp_up_us);
  EXPECT_EQ(radio.info().caps, expected.caps);
  EXPECT_EQ(radio.info().strobe_jitter_us, expected.strobe_jitter_us);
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
  EXPECT_EQ(events.ends[0].crc, ::bridle::CrcState::OK);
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
  EXPECT_EQ(events.ends[0].crc, ::bridle::CrcState::BAD);
  EXPECT_EQ(events.ends[0].bytes.size(), 16U);
}

TEST_F(SimRadioTest, OverlappingFramesCollideTheFirstArrivesGarbledAndTheSecondIsNotSeen) {
  radio.receive(CH20);
  send(CH20, 1000);  // ends 1704
  send(CH20, 1200);  // its SFD ends at 1360, inside the first frame
  clock.advance_to(10000);
  EXPECT_EQ(events.starts.size(), 1U);  // locked onto the first only
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].crc, ::bridle::CrcState::BAD);
}

TEST_F(SimRadioTest, ALaterFrameIsReceivedNormallyAfterACollision) {
  radio.receive(CH20);
  send(CH20, 1000);
  send(CH20, 1200);
  send(CH20, 5000);
  clock.advance_to(10000);
  ASSERT_EQ(events.ends.size(), 2U);
  EXPECT_EQ(events.ends[1].crc, ::bridle::CrcState::OK);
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

TEST_F(SimRadioTest, RssiIsTheEnergyOnTheFrequencyWhileListening) {
  int8_t dbm = 0;
  EXPECT_FALSE(radio.read_rssi(dbm));  // idle
  radio.receive(CH20);
  EXPECT_TRUE(radio.read_rssi(dbm));
  EXPECT_EQ(dbm, SimAir::NOISE_FLOOR_DBM);
  send(CH20, 1000, false, IO_SFD, -48);
  clock.advance_to(1300);
  EXPECT_TRUE(radio.read_rssi(dbm));
  EXPECT_EQ(dbm, -48);
}

TEST_F(SimRadioTest, ResetReturnsTheRadioToItsPowerUpState) {
  radio.receive(CH20);
  radio.set_tx_power(8);
  send(CH20, 1000);
  clock.advance_to(1300);  // a frame is being received
  radio.reset();
  clock.advance_to(5000);
  EXPECT_TRUE(events.ends.empty());  // the frame in progress is gone with the core
  int8_t dbm = 0;
  EXPECT_FALSE(radio.read_rssi(dbm));  // idle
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
  int8_t dbm = 0;
  EXPECT_TRUE(radio.read_rssi(dbm));
  // The earliest frame that is heard: the receiver is up 40 µs after its own frame ended, and needs the sync lead
  // before the SFD of the frame ends (160 µs after the frame starts).
  send(CH20, 704 + ramp() + ::kite::models::nrf52840::RX_SYNC_LEAD_US - 160);
  clock.advance_to(5000);
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].crc, ::bridle::CrcState::OK);

  SimClock clock2;
  SimAir air2(clock2);
  SimRadio radio2(clock2, air2, 0);
  Events events2;
  radio2.attach(&events2, 0);
  request.then_rx = false;
  radio2.transmit(request);
  clock2.advance_to(704);
  EXPECT_FALSE(radio2.read_rssi(dbm));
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
  EXPECT_EQ(other_events.ends[0].crc, ::bridle::CrcState::OK);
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

TEST_F(SimRadioTest, TheCheckLooksAtTheChannelJustBeforeTheStartNotWhenTheCommandCame) {
  // Busy until 704; the frame is to start at 1000, so the check (at 1000 - ramp-up) finds it quiet.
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
  EXPECT_TRUE(events.busy.empty());
  EXPECT_EQ(air.device_frames().size(), 1U);
}

}  // namespace
