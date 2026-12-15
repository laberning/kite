/// @file sx1262_core_test.cpp
/// @brief The core running the real SX1262 port over a scripted bus: what a command that waits does to the
/// chip, and when a `get_rssi` is answered. The core and the port are tested apart elsewhere; this is the one place
/// where the wait of spec §2.2 is checked against what the chip is told (a frame is never cut off, a reading is
/// never taken before the receiver listens).
/// @ingroup kite_tests

#include "core/kite_core.h"
#include "models/sx1262_gfsk.h"
#include "ports/sx1262/radio_sx1262.h"
#include "support/fake_hal.h"
#include "support/io868.h"
#include "support/scripted_spi.h"
#include "support/wire.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

namespace {

using namespace kite::test;
using kite::core::RadioState;
using kite::ports::sx1262::RadioSx1262;
namespace m = kite::models::sx1262;
namespace io868 = kite::test::io868;
namespace codec = kite::codec;
using ::bridle::MsgType;

constexpr uint8_t SET_STANDBY = 0x80;
constexpr uint8_t SET_RX = 0x82;
constexpr uint8_t SET_RF_FREQUENCY = 0x86;
constexpr uint8_t GET_RSSI_INST = 0x15;
constexpr uint8_t GET_RX_BUFFER = 0x13;
constexpr uint8_t GET_PACKET_STATUS = 0x14;
constexpr uint8_t READ_BUFFER = 0x1E;

/// A core with the SX1262 port as radio 0, configured as an io 868 co-processor and receiving on channel 2.
class Sx1262UnderTheCore : public ::testing::Test {
 public:
  Sx1262UnderTheCore()
      : core(kite::core::DeviceInfo{"0.0.0-test", "test-board", ::bridle::Chip::NRF52840, 0}, platform),
        port(spi, platform, kite::ports::sx1262::Board{}) {
    core.add_radio(port);
    core.set_profile(0, ::bridle::PhyProfile::GFSK_RAW);
    kite::core::GfskParams applied;
    EXPECT_TRUE(core.check_gfsk(0, io868::params(250000), applied));
    core.set_gfsk(0, applied);
    spi.reply(GET_RX_BUFFER, {0, 0, io868::RX_CAPTURE_BYTES, 0x80});
    spi.reply(GET_PACKET_STATUS, {0, 0, 0, 144, 150});
    Bytes frame{0, 0, 0};
    frame.insert(frame.end(), io868::RX_CAPTURE_BYTES, 0xA5);
    spi.reply(READ_BUFFER, frame);
    core.rx_on(0, io868::CH2, false);
    run();
  }

  using Bytes = std::vector<uint8_t>;
  FakePlatform platform;
  ScriptedSpi spi{&platform};
  kite::core::KiteCore core;
  RadioSx1262 port;

  /// One pass of the port, with the clock at its current time.
  void run() { port.poll(); }
  /// Moves the clock to @p t_us and runs the port once.
  void at(uint32_t t_us) {
    platform.advance_to(t_us);
    run();
  }
  /// A DIO1 edge at @p t_us carrying the IRQ bits @p irq, and the port's pass that reads it.
  void edge(uint32_t t_us, uint16_t irq) {
    spi.irq(irq);
    spi.edges.push_back(t_us);
    at(t_us);
  }
  /// The replies the core has queued, oldest first.
  std::vector<Wire> drain() {
    std::vector<Wire> out;
    kite::core::QueuedEvent e;
    while (core.queue().pop(e))
      out.push_back({e.msg_type, 0, std::vector<uint8_t>(e.body, e.body + e.len)});
    return out;
  }
  /// The `rx_scan` over the three channels, 2.7 ms per channel.
  codec::RxScan scan_command() {
    list.clear();
    for (const uint32_t f : {io868::CH1, io868::CH2, io868::CH3}) {
      for (int i = 0; i < 4; i++)
        list.push_back(static_cast<uint8_t>(f >> (8 * i)));
    }
    codec::RxScan scan;
    scan.dwell_us = 2700;
    scan.hold_us = 0;
    scan.num_freqs = 3;
    scan.freqs = list.data();
    return scan;
  }
  Bytes list;
};

TEST_F(Sx1262UnderTheCore, AnRxScanBehindAFrameWaitsAndTheChipIsNotTouchedUntilTheFrameIsOver) {
  edge(10000, m::IRQ_PREAMBLE_DETECTED | m::IRQ_SYNC_WORD_VALID);  // a frame is arriving
  ASSERT_EQ(core.state(0), RadioState::RECEIVING);
  spi.clear_log();
  core.rx_scan(0, scan_command());  // acked by the dispatcher, applied after the frame
  EXPECT_TRUE(core.command_waiting(0));
  at(10500);
  at(11000);
  EXPECT_TRUE(spi.frames_with(SET_STANDBY).empty()) << "the chip is not stood down while the frame arrives";
  EXPECT_TRUE(spi.frames_with(SET_RX).empty());
  EXPECT_TRUE(spi.frames_with(SET_RF_FREQUENCY).empty());
  edge(10000 + 2000, m::IRQ_RX_DONE);  // the frame ends
  EXPECT_FALSE(core.command_waiting(0));
  at(12500);
  EXPECT_FALSE(spi.frames_with(SET_RF_FREQUENCY).empty()) << "the scan starts once the frame is over";
  EXPECT_EQ(core.state(0), RadioState::SCAN);
}

TEST_F(Sx1262UnderTheCore, ARetuneBehindAFrameWaitsAndAGetRssiBehindItIsRadioBusyAtOnce) {
  edge(10000, m::IRQ_PREAMBLE_DETECTED | m::IRQ_SYNC_WORD_VALID);
  spi.clear_log();
  core.rx_on(0, io868::CH3, false);
  EXPECT_TRUE(core.command_waiting(0)) << "the dispatcher answers get_rssi `radio_busy` while this holds";
  at(11000);
  EXPECT_TRUE(spi.frames_with(SET_RF_FREQUENCY).empty());
}

TEST_F(Sx1262UnderTheCore, AGetRssiRightAfterARetuneIsAnsweredWhenTheNewFrequencyIsSettledNotBefore) {
  platform.advance_to(1000000);  // channel 2 has been listened on for a long time
  core.rx_on(0, io868::CH3, false);
  core.request_rssi(0, 7);
  spi.clear_log();
  spi.reply(GET_RSSI_INST, {0, 0, 100});  // -50 dBm
  run();                                  // the retune
  EXPECT_TRUE(drain().empty());
  EXPECT_TRUE(core.reading_pending());
  at(1000000 + m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US - 1);
  EXPECT_TRUE(drain().empty());
  at(1000000 + m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US);
  const auto replies = drain();
  ASSERT_EQ(replies.size(), 1U);
  EXPECT_EQ(replies[0].msg_type, static_cast<uint8_t>(MsgType::RSSI));
  codec::Rssi rssi;
  ASSERT_TRUE(decode_body(replies[0], rssi));
  EXPECT_EQ(rssi.cmd_seq, 7);
  EXPECT_EQ(rssi.rssi_dbm, -50);
  EXPECT_FALSE(core.reading_pending());
  const auto ops = spi.opcodes();
  EXPECT_LT(std::find(ops.begin(), ops.end(), SET_RX), std::find(ops.begin(), ops.end(), GET_RSSI_INST));
}

TEST_F(Sx1262UnderTheCore, AReadingDuringAScanWithTheShortestDwellIsTakenFreshAndTheScanGoesOnAfterIt) {
  core.rx_scan(0, [&] {
    codec::RxScan scan = scan_command();
    scan.dwell_us = 200;  // shorter than the receiver's start-up and settle
    return scan;
  }());
  run();  // the receiver starts on the first frequency at t = 0 and is trusted from RX_ON_LATENCY_US + RSSI_SETTLE_US
  platform.advance_to(150);
  core.request_rssi(0, 9);
  spi.clear_log();
  spi.reply(GET_RSSI_INST, {0, 0, 100});
  at(205);  // the dwell is over (200), the receiver is not settled yet
  EXPECT_TRUE(spi.frames_with(SET_RF_FREQUENCY).empty()) << "the dwell is extended: no retune restarts the receiver";
  EXPECT_TRUE(drain().empty());
  at(m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US + 5);
  const auto replies = drain();
  ASSERT_EQ(replies.size(), 1U) << "answered by the reading of the receiver that was already listening";
  EXPECT_EQ(replies[0].msg_type, static_cast<uint8_t>(MsgType::RSSI));
  at(m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US + 10);
  EXPECT_FALSE(spi.frames_with(SET_RF_FREQUENCY).empty()) << "the scan goes on with the next frequency";
}

}  // namespace
