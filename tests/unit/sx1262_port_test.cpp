/// @file sx1262_port_test.cpp
/// @brief `ports/sx1262/radio_sx1262.h` against a scripted SPI bus: the exact command bytes of the
/// start-up, of receiving, of a transmission and of the clear-channel check, the intent that is stored
/// and run later, the DIO1 edges that become core events with their times, and the faults.
/// @ingroup kite_tests

#include "ports/sx1262/radio_sx1262.h"

#include "core/profile_gfsk.h"
#include "support/fake_hal.h"
#include "support/io868.h"
#include "support/recording_events.h"
#include "support/scripted_spi.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

namespace {

using kite::ports::sx1262::Board;
using kite::ports::sx1262::RadioSx1262;
using kite::test::FakePlatform;
using kite::test::RecordingEvents;
using kite::test::ScriptedSpi;
namespace hal = kite::hal;
namespace io868 = kite::test::io868;
namespace m = kite::models::sx1262;
namespace gfsk = kite::core::gfsk;
using Bytes = std::vector<uint8_t>;
using Kind = ScriptedSpi::Kind;

using io868::BITRATE;
using io868::CH2;
using io868::CH3;
using io868::RX_CAPTURE_BYTES;

// The opcodes of the chip's command set, as the datasheet names them.
constexpr uint8_t SET_STANDBY = 0x80;
constexpr uint8_t SET_RX = 0x82;
constexpr uint8_t SET_TX = 0x83;
constexpr uint8_t SET_RF_FREQUENCY = 0x86;
constexpr uint8_t SET_MODULATION = 0x8B;
constexpr uint8_t SET_PACKET_PARAMS = 0x8C;
constexpr uint8_t SET_TX_PARAMS = 0x8E;
constexpr uint8_t CLEAR_IRQ = 0x02;
constexpr uint8_t GET_IRQ = 0x12;
constexpr uint8_t GET_RSSI_INST = 0x15;
constexpr uint8_t WRITE_REGISTER = 0x0D;
constexpr uint8_t READ_REGISTER = 0x1D;
constexpr uint8_t WRITE_BUFFER = 0x0E;
constexpr uint8_t READ_BUFFER = 0x1E;
constexpr uint8_t GET_RX_BUFFER = 0x13;
constexpr uint8_t GET_PACKET_STATUS = 0x14;
constexpr uint8_t GET_DEVICE_ERRORS = 0x17;
constexpr uint8_t CLEAR_DEVICE_ERRORS = 0x07;
constexpr uint8_t SET_DIO3_TCXO = 0x97;
constexpr uint8_t CALIBRATE = 0x89;

/// A port on a scripted bus, configured for io 868, attached to a recording core: what a test, or a sweep of
/// tests that builds the rig again each time, starts from.
class PortRig {
 public:
  FakePlatform platform;
  ScriptedSpi spi{&platform};
  RadioSx1262 radio{spi, platform, Board{}};
  RecordingEvents events;

  /// Attaches the core (unless @p attach_core is false), sets the io 868 modem and power, and scripts the chip's
  /// answers for a frame.
  /// @param attach_core false for a port nobody listens to.
  /// @return false when the port refuses the modem params.
  bool configure(bool attach_core = true) {
    if (attach_core)
      radio.attach(&events, 1);
    hal::GfskConfig applied;
    if (!radio.check_gfsk(io868::modem(), applied))
      return false;
    radio.set_gfsk(applied);
    radio.set_tx_power(14);
    spi.reply(GET_RX_BUFFER, {0, 0, RX_CAPTURE_BYTES, 0x80});
    spi.reply(GET_PACKET_STATUS, {0, 0, 0, 144, 150});  // RssiSync raw 144: -72 dBm
    spi.reply(READ_BUFFER, payload_reply());
    return true;
  }
  /// What `ReadBuffer` clocks in: status, the nop's echo, then the frame.
  static Bytes payload_reply() {
    Bytes reply{0, 0, 0};
    for (uint8_t i = 0; i < RX_CAPTURE_BYTES; i++)
      reply.push_back(static_cast<uint8_t>(0xA0 + i));
    return reply;
  }
  static Bytes frame_bytes() {
    Bytes bytes;
    for (uint8_t i = 0; i < RX_CAPTURE_BYTES; i++)
      bytes.push_back(static_cast<uint8_t>(0xA0 + i));
    return bytes;
  }
  /// Starts receiving on @p freq and runs it; the log is empty afterwards.
  void start_rx(uint32_t freq = CH2) {
    radio.receive(freq);
    radio.poll();
    spi.clear_log();
  }
  /// A frame of 16 bytes with @p preamble bytes of preamble, queued for transmission.
  hal::TxRequest tx_request(uint16_t preamble, bool then_rx = false, bool cca = false) {
    payload_.assign(16, 0xA0);
    hal::TxRequest request;
    request.freq_hz = CH2;
    request.psdu = payload_.data();
    request.len = static_cast<uint8_t>(payload_.size());
    request.preamble_bytes = preamble;
    request.then_rx = then_rx;
    request.cca = cca;
    request.cca_threshold_dbm = -90;
    return request;
  }
  /// The index in the log of the first RF-switch entry that turns the receive path on, or -1.
  int rf_enable_on_index() const {
    for (size_t i = 0; i < spi.log.size(); i++) {
      if (spi.log[i].kind == Kind::RX_ENABLE && spi.log[i].flag)
        return static_cast<int>(i);
    }
    return -1;
  }
  /// The index in the log of the first entry of @p kind (and with @p opcode for a transfer), or -1.
  int index_of(Kind kind, int opcode = -1) const {
    for (size_t i = 0; i < spi.log.size(); i++) {
      if (spi.log[i].kind == kind && (opcode < 0 || spi.log[i].bytes[0] == opcode))
        return static_cast<int>(i);
    }
    return -1;
  }
  Bytes payload_;
};

/// The rig as a test fixture.
class Sx1262PortTest : public ::testing::Test, public PortRig {
 public:
  void SetUp() override { ASSERT_TRUE(configure()); }
};

// === Start-up ===

TEST_F(Sx1262PortTest, TheStartUpResetsCalibratesTheTcxoAndConfiguresTheChipInTheDatasheetOrder) {
  ASSERT_TRUE(radio.init());
  EXPECT_EQ(spi.log.front().kind, Kind::RESET);
  const Bytes opcodes = spi.opcodes();
  const Bytes expected{SET_STANDBY,   SET_DIO3_TCXO,  CALIBRATE,  GET_DEVICE_ERRORS, SET_STANDBY, 0x96, 0x9D,
                       0x93,          0x8A,           0x98,       WRITE_REGISTER,    0x95,        0x8F, 0x08,
                       READ_REGISTER, WRITE_REGISTER, SET_STANDBY};
  EXPECT_EQ(opcodes, expected);
  const auto frames = spi.frames();
  EXPECT_EQ(frames[0], (Bytes{SET_STANDBY, 0x00}));                          // RC oscillator first
  EXPECT_EQ(frames[1], (Bytes{SET_DIO3_TCXO, 0x02, 0x00, 0x01, 0x40}));      // 1.8 V, 5 ms = 320 units
  EXPECT_EQ(frames[4], (Bytes{SET_STANDBY, 0x01}));                          // then the crystal
  EXPECT_EQ(frames.back(), (Bytes{SET_STANDBY, 0x01}));                      // and again once calibration is over
  EXPECT_EQ(frames[5], (Bytes{0x96, 0x01}));                                 // DC-DC
  EXPECT_EQ(frames[6], (Bytes{0x9D, 0x01}));                                 // DIO2 drives the RF switch
  EXPECT_EQ(frames[7], (Bytes{0x93, 0x30}));                                 // fall back to STDBY_XOSC
  EXPECT_EQ(frames[8], (Bytes{0x8A, 0x00}));                                 // GFSK
  EXPECT_EQ(frames[9], (Bytes{0x98, 0xD7, 0xDB}));                           // image calibration, 863-870 MHz
  EXPECT_EQ(frames[10], (Bytes{WRITE_REGISTER, 0x08, 0xAC, 0x96}));          // boosted RX gain
  EXPECT_EQ(frames[11], (Bytes{0x95, 0x04, 0x07, 0x00, 0x01}));              // PA
  EXPECT_EQ(frames[13], (Bytes{0x08, 0x00, 0x0F, 0x00, 0x0F, 0, 0, 0, 0}));  // four IRQs, all on DIO1
  EXPECT_EQ(frames[14], (Bytes{READ_REGISTER, 0x08, 0xD8, 0, 0}));           // the PA clamp erratum: read ...
  EXPECT_EQ(frames[15], (Bytes{WRITE_REGISTER, 0x08, 0xD8, 0x1E}));          // ... and set bits 4:1
  EXPECT_TRUE(events.faults.empty());
}

TEST_F(Sx1262PortTest, TheClampErratumKeepsTheOtherBitsOfTheRegister) {
  spi.reply(READ_REGISTER, {0, 0, 0, 0, 0xC1});
  ASSERT_TRUE(radio.init());
  EXPECT_EQ(spi.frames_with(WRITE_REGISTER).back(), (Bytes{WRITE_REGISTER, 0x08, 0xD8, 0xDF}));  // 0xC1 | 0x1E
}

TEST_F(Sx1262PortTest, ATcxoThatIsNotUpAfterFiveMillisecondsIsGivenTenAndThenFifty) {
  spi.reply_once(GET_DEVICE_ERRORS, {0, 0, 0x00, 0x20});  // XOSC start error
  spi.reply_once(GET_DEVICE_ERRORS, {0, 0, 0x00, 0x20});
  ASSERT_TRUE(radio.init());
  const auto tcxo = spi.frames_with(SET_DIO3_TCXO);
  ASSERT_EQ(tcxo.size(), 3U);
  EXPECT_EQ(tcxo[0], (Bytes{SET_DIO3_TCXO, 0x02, 0x00, 0x01, 0x40}));  // 5 ms = 320 units
  EXPECT_EQ(tcxo[1], (Bytes{SET_DIO3_TCXO, 0x02, 0x00, 0x02, 0x80}));  // 10 ms
  EXPECT_EQ(tcxo[2], (Bytes{SET_DIO3_TCXO, 0x02, 0x00, 0x0C, 0x80}));  // 50 ms
  EXPECT_EQ(spi.frames_with(CLEAR_DEVICE_ERRORS).size(), 2U);
  std::vector<uint32_t> delays;
  for (const auto &e : spi.log) {
    if (e.kind == Kind::DELAY)
      delays.push_back(e.us);
  }
  EXPECT_EQ(delays, (std::vector<uint32_t>{6000, 11000, 51000}));
}

TEST_F(Sx1262PortTest, DeviceErrorsAfterTheLastTryAreAFault) {
  spi.reply(GET_DEVICE_ERRORS, {0, 0, 0x00, 0x20});
  EXPECT_FALSE(radio.init());
  EXPECT_EQ(events.faults, (std::vector<uint16_t>{kite::ports::sx1262::fault::DEVICE_ERRORS}));
}

TEST_F(Sx1262PortTest, ABusyThatNeverFallsDuringTheResetIsAFault) {
  spi.busy_stuck = true;
  EXPECT_FALSE(radio.init());
  EXPECT_EQ(events.faults, (std::vector<uint16_t>{kite::ports::sx1262::fault::BUSY_TIMEOUT}));
}

TEST_F(Sx1262PortTest, ATcxoVoltageOfTheBoardIsSent) {
  RadioSx1262 other{spi, platform, Board{0x01}};  // 1.7 V
  ASSERT_TRUE(other.init());
  EXPECT_EQ(spi.frames_with(SET_DIO3_TCXO)[0][1], 0x01);
}

// === Intent ===

TEST_F(Sx1262PortTest, TheCoreCallsOnlyStoreWhatTheyWantAndNothingRunsBeforePoll) {
  radio.receive(CH2);
  radio.idle();
  radio.receive(CH3);
  EXPECT_TRUE(spi.log.empty());
  radio.poll();
  EXPECT_FALSE(spi.log.empty());
}

TEST_F(Sx1262PortTest, ASecondReceiveBeforeThePollReplacesTheFirst) {
  radio.receive(CH2);
  radio.receive(CH3);
  radio.poll();
  const auto tunes = spi.frames_with(SET_RF_FREQUENCY);
  ASSERT_EQ(tunes.size(), 1U);
  const uint32_t reg = m::frequency_register(CH3);
  EXPECT_EQ(tunes[0], (Bytes{SET_RF_FREQUENCY, static_cast<uint8_t>(reg >> 24), static_cast<uint8_t>(reg >> 16),
                             static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg)}));
}

TEST_F(Sx1262PortTest, ReceivingProgramsTheModemTheFrequencyAndTheIrqsThenSwitchesTheRfPathOnAndStartsRx) {
  radio.receive(CH2);
  radio.poll();
  const auto frames = spi.frames();
  const Bytes opcodes = spi.opcodes();
  EXPECT_EQ(opcodes, (Bytes{SET_MODULATION, WRITE_REGISTER, SET_PACKET_PARAMS, SET_RF_FREQUENCY, CLEAR_IRQ, SET_RX}));
  EXPECT_EQ(frames[0], (Bytes{SET_MODULATION, 0x00, 0x68, 0x2B, 0x0B, 0x0B, 0x00, 0x4E, 0xA5}));
  EXPECT_EQ(frames[1], (Bytes{WRITE_REGISTER, 0x06, 0xC0, 0x57, 0xFD, 0x99, 0, 0, 0, 0, 0}));
  EXPECT_EQ(frames[2], (Bytes{SET_PACKET_PARAMS, 0x00, 0x40, 0x04, 0x18, 0x00, 0x00, RX_CAPTURE_BYTES, 0x01, 0x00}));
  EXPECT_EQ(frames[3], (Bytes{SET_RF_FREQUENCY, 0x36, 0x4F, 0x33, 0x33}));
  EXPECT_EQ(frames[4], (Bytes{CLEAR_IRQ, 0xFF, 0xFF}));
  EXPECT_EQ(frames[5], (Bytes{SET_RX, 0xFF, 0xFF, 0xFF}));
  const int rf_on = rf_enable_on_index();
  ASSERT_GE(rf_on, 0);
  EXPECT_GT(rf_on, index_of(Kind::TRANSFER, CLEAR_IRQ));
  EXPECT_LT(rf_on, index_of(Kind::TRANSFER, SET_RX));
}

TEST_F(Sx1262PortTest, TheModemIsOnlyReprogrammedWhenItChanged) {
  start_rx();
  radio.receive(CH3);
  radio.poll();
  EXPECT_EQ(spi.opcodes(), (Bytes{SET_STANDBY, SET_RF_FREQUENCY, CLEAR_IRQ, SET_RX}));  // no modulation again
  spi.clear_log();
  hal::GfskConfig changed = io868::modem();
  changed.rx_bw_hz = 156200;
  hal::GfskConfig applied;
  ASSERT_TRUE(radio.check_gfsk(changed, applied));
  radio.set_gfsk(applied);
  radio.receive(CH3);
  radio.poll();
  EXPECT_EQ(spi.frames_with(SET_MODULATION).size(), 1U);
  EXPECT_EQ(spi.frames_with(SET_MODULATION)[0][5], 0x1A);  // 156.2 kHz
}

TEST_F(Sx1262PortTest, AfterATransmissionOnlyTheReceiversPacketParamsAreSentAgain) {
  radio.transmit(tx_request(1024, true));
  radio.poll();
  spi.irq(m::IRQ_TX_DONE);
  spi.edges.push_back(300000);
  radio.poll();
  EXPECT_EQ(spi.frames_with(SET_MODULATION).size(), 1U);  // once, before the transmission
  const auto packets = spi.frames_with(SET_PACKET_PARAMS);
  ASSERT_EQ(packets.size(), 3U);  // the receiver's first, the frame's, and the receiver's again
  EXPECT_EQ(packets.back(),
            (Bytes{SET_PACKET_PARAMS, 0x00, 0x40, 0x04, 0x18, 0x00, 0x00, RX_CAPTURE_BYTES, 0x01, 0x00}));
}

TEST_F(Sx1262PortTest, AReceiveOnTheFrequencyItAlreadyHasStillStandsTheChipDownAndRearmsIt) {
  start_rx();
  radio.receive(CH2);  // what the core does after rx_abort(no_sync_after_preamble)
  radio.poll();
  EXPECT_EQ(spi.opcodes(), (Bytes{SET_STANDBY, SET_RF_FREQUENCY, CLEAR_IRQ, SET_RX}));
  EXPECT_EQ(spi.frames_with(CLEAR_IRQ)[0], (Bytes{CLEAR_IRQ, 0xFF, 0xFF}));  // the stale IRQ word is gone
}

TEST_F(Sx1262PortTest, IdleStandsTheChipDownAndSwitchesTheRfPathOff) {
  start_rx();
  radio.idle();
  radio.poll();
  EXPECT_EQ(spi.frames(), (std::vector<Bytes>{{SET_STANDBY, 0x01}}));
  EXPECT_FALSE(spi.log.back().flag);
  EXPECT_EQ(spi.log.back().kind, Kind::RX_ENABLE);
}

TEST_F(Sx1262PortTest, AProfileChangeForgetsTheModemAndIdles) {
  start_rx();
  radio.set_profile(::bridle::PhyProfile::GFSK_RAW);
  radio.poll();
  EXPECT_EQ(spi.opcodes(), (Bytes{SET_STANDBY}));
  radio.receive(CH2);
  radio.poll();  // no bit rate: the modem is not programmed
  EXPECT_TRUE(spi.frames_with(SET_MODULATION).empty());
}

TEST_F(Sx1262PortTest, TheModelRefusesWhatTheChipCannotDo) {
  hal::GfskConfig wanted = io868::modem();
  wanted.bitrate_bps = 1000000;
  hal::GfskConfig applied;
  EXPECT_FALSE(radio.check_gfsk(wanted, applied));
}

// === Events from DIO1 ===

TEST_F(Sx1262PortTest, APreambleEdgeBecomesOnPreambleWithTheCapturedTimeAndItsIrqWordIsCleared) {
  start_rx();
  spi.irq(m::IRQ_PREAMBLE_DETECTED);
  spi.edges.push_back(1234);
  platform.now_ = 5000;  // the poll runs much later than the edge: the capture is what counts
  radio.poll();
  EXPECT_EQ(events.preambles, (std::vector<uint32_t>{1234}));
  EXPECT_EQ(spi.frames_with(CLEAR_IRQ)[0], (Bytes{CLEAR_IRQ, 0x00, 0x04}));
  EXPECT_TRUE(events.starts.empty());
}

TEST_F(Sx1262PortTest, ASyncWordEdgeBecomesOnFrameStartWithTheRxCaptureBytesDeadline) {
  start_rx();
  spi.irq(m::IRQ_SYNC_WORD_VALID);
  spi.edges.push_back(20000);
  radio.poll();
  ASSERT_EQ(events.starts.size(), 1U);
  EXPECT_EQ(events.starts[0].first, 20000U);
  EXPECT_EQ(events.starts[0].second, gfsk::rx_end_deadline_us(20000, RX_CAPTURE_BYTES, BITRATE, m::RX_END_MARGIN_US));
}

TEST_F(Sx1262PortTest, APreambleAndASyncWordThatShareAnEdgeGetTheSyncTimeFromTheSyncAirtime) {
  start_rx();
  spi.irq(m::IRQ_PREAMBLE_DETECTED | m::IRQ_SYNC_WORD_VALID);
  spi.edges.push_back(10000);
  radio.poll();
  EXPECT_EQ(events.preambles, (std::vector<uint32_t>{10000}));
  ASSERT_EQ(events.starts.size(), 1U);
  EXPECT_EQ(events.starts[0].first, 10000U + gfsk::bytes_us(3, BITRATE));
}

TEST_F(Sx1262PortTest, ACompleteFrameIsReadWithItsRssiAndTheChipIsListeningAgainBeforeTheCoreHearsOfIt) {
  start_rx();
  spi.irq(m::IRQ_PREAMBLE_DETECTED);
  spi.edges.push_back(1000);
  radio.poll();
  spi.irq(m::IRQ_SYNC_WORD_VALID);
  spi.edges.push_back(3000);
  radio.poll();
  spi.clear_log();
  size_t log_size_in_callback = 0;
  events.during_frame_end = [&] { log_size_in_callback = spi.log.size(); };
  spi.irq(m::IRQ_RX_DONE);
  spi.edges.push_back(3000 + gfsk::bytes_us(RX_CAPTURE_BYTES, BITRATE));
  radio.poll();
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].t_us, 3000U);  // the sync word's time
  EXPECT_EQ(events.ends[0].freq_hz, CH2);
  EXPECT_EQ(events.ends[0].bytes, frame_bytes());
  EXPECT_EQ(events.ends[0].rssi_dbm, -72);
  EXPECT_EQ(events.ends[0].fcs, ::bridle::FcsState::NOT_CHECKED);
  EXPECT_EQ(spi.frames_with(READ_BUFFER)[0],
            (Bytes{READ_BUFFER, 0x80, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                   0,           0,    0,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
  // The re-arm (the last SetRx) is in the log by the time the core is told.
  EXPECT_EQ(spi.opcodes().back(), SET_RX);
  EXPECT_EQ(log_size_in_callback, spi.log.size());
}

TEST_F(Sx1262PortTest, ARxDoneThatShareditsEdgeWithTheSyncWordDerivesTheSyncTimeFromTheCapture) {
  start_rx();
  spi.irq(m::IRQ_SYNC_WORD_VALID | m::IRQ_RX_DONE);
  spi.edges.push_back(50000);
  radio.poll();
  ASSERT_EQ(events.starts.size(), 1U);
  EXPECT_EQ(events.starts[0].first, 50000U - gfsk::bytes_us(RX_CAPTURE_BYTES, BITRATE));
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_EQ(events.ends[0].t_us, 50000U - gfsk::bytes_us(RX_CAPTURE_BYTES, BITRATE));
}

TEST_F(Sx1262PortTest, TheEndEdgeIsTheFramesEndTimeOnlyWhenRxDoneRaisedIt) {
  start_rx();
  spi.irq(m::IRQ_SYNC_WORD_VALID);
  spi.edges.push_back(3000);
  radio.poll();
  spi.irq(m::IRQ_RX_DONE);
  spi.edges.push_back(13200);
  radio.poll();
  ASSERT_EQ(events.ends.size(), 1U);
  EXPECT_TRUE(events.ends[0].has_end);
  EXPECT_EQ(events.ends[0].end_us, 13200U);
  spi.irq(m::IRQ_SYNC_WORD_VALID | m::IRQ_RX_DONE);  // one read for both: the edge is the sync word's
  spi.edges.push_back(50000);
  radio.poll();
  ASSERT_EQ(events.ends.size(), 2U);
  EXPECT_FALSE(events.ends[1].has_end);
}

TEST_F(Sx1262PortTest, AnEndSignalIsPendingFromTheEdgeUntilThePortHasReadIt) {
  start_rx();
  EXPECT_FALSE(radio.rx_end_pending());
  spi.irq(m::IRQ_SYNC_WORD_VALID);
  spi.edges.push_back(3000);
  radio.poll();  // a frame is open
  EXPECT_FALSE(radio.rx_end_pending());
  spi.edges.push_back(13200);  // RxDone: captured, not yet read
  EXPECT_TRUE(radio.rx_end_pending());
  spi.irq(m::IRQ_RX_DONE);
  radio.poll();
  EXPECT_FALSE(radio.rx_end_pending());
}

TEST_F(Sx1262PortTest, AnEdgeWithNoBitSetIsIgnored) {
  start_rx();
  spi.irq(0);
  spi.edges.push_back(1);
  radio.poll();
  EXPECT_TRUE(events.preambles.empty());
  EXPECT_TRUE(events.starts.empty());
  EXPECT_TRUE(spi.frames_with(CLEAR_IRQ).empty());
}

TEST_F(Sx1262PortTest, TheCoreMayAskForANewIntentFromTheFrameEndCallback) {
  start_rx();
  events.during_frame_end = [&] { radio.receive(CH3); };
  spi.irq(m::IRQ_SYNC_WORD_VALID | m::IRQ_RX_DONE);
  spi.edges.push_back(50000);
  radio.poll();
  // The frame end re-armed the chip on CH2; the intent the callback stored is carried out in the same pass.
  const uint32_t reg = m::frequency_register(CH3);
  EXPECT_EQ(spi.frames_with(SET_RF_FREQUENCY).back()[4], static_cast<uint8_t>(reg));
  EXPECT_EQ(spi.frames_with(SET_RF_FREQUENCY).size(), 2U);
}

TEST_F(Sx1262PortTest, NoTransferEverRunsInsideACriticalSectionAndEveryCallbackDoes) {
  start_rx();
  spi.irq(m::IRQ_SYNC_WORD_VALID | m::IRQ_RX_DONE);
  spi.edges.push_back(50000);
  radio.poll();
  radio.transmit(tx_request(8));
  radio.poll();
  EXPECT_FALSE(spi.transfer_in_critical_section);
  EXPECT_GE(platform.max_critical_depth_, 1U);
  EXPECT_TRUE(platform.exits_in_order_);
  EXPECT_EQ(platform.critical_depth_, 0U);
}

// === Signal readings (spec §3.1 get_rssi) ===

/// The time a reading is trusted after `SetRx` finished: the chip's start-up and the RSSI settle.
constexpr uint32_t RSSI_READY_US = m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US;

TEST_F(Sx1262PortTest, ARssiRequestIsAnsweredOnlyOnceTheReceiverHasSettledAndWithTheChipsLevelThen) {
  platform.now_ = 1000;
  start_rx();
  radio.request_rssi();
  spi.reply(GET_RSSI_INST, {0, 0, 120});  // -60 dBm
  platform.now_ = 1000 + RSSI_READY_US - 1;
  radio.poll();
  EXPECT_TRUE(events.readings.empty());
  EXPECT_TRUE(spi.frames_with(GET_RSSI_INST).empty()) << "no reading is taken before the receiver is trusted";
  platform.now_ = 1000 + RSSI_READY_US;
  radio.poll();
  EXPECT_EQ(events.readings, std::vector<int8_t>{-60});
  EXPECT_EQ(spi.frames_with(GET_RSSI_INST).size(), 1U);
}

TEST_F(Sx1262PortTest, EveryRequestTakesANewReadingAndNothingIsKeptBetweenThem) {
  start_rx();
  platform.now_ = 10000000;  // a channel listened on for a long time
  spi.reply_once(GET_RSSI_INST, {0, 0, 120});
  spi.reply_once(GET_RSSI_INST, {0, 0, 100});
  radio.request_rssi();
  radio.poll();
  radio.poll();  // nothing is open: the port reads nothing on its own
  platform.now_ += 1;
  radio.request_rssi();
  radio.poll();
  EXPECT_EQ(events.readings, (std::vector<int8_t>{-60, -50}));
  EXPECT_EQ(spi.frames_with(GET_RSSI_INST).size(), 2U);
}

TEST_F(Sx1262PortTest, ARequestRightAfterARetuneWaitsForTheNewFrequencyAndReadsAfterIt) {
  start_rx(CH2);
  platform.now_ = 10000000;
  radio.receive(CH3);
  radio.request_rssi();
  spi.clear_log();
  spi.reply(GET_RSSI_INST, {0, 0, 100});
  radio.poll();  // the retune runs: SetRfFrequency, SetRx
  EXPECT_TRUE(events.readings.empty());
  EXPECT_TRUE(spi.frames_with(GET_RSSI_INST).empty());
  platform.now_ += RSSI_READY_US;
  radio.poll();
  EXPECT_EQ(events.readings, std::vector<int8_t>{-50});
  const auto ops = spi.opcodes();
  const auto tune = std::find(ops.begin(), ops.end(), SET_RF_FREQUENCY);
  const auto rx = std::find(ops.begin(), ops.end(), SET_RX);
  const auto read = std::find(ops.begin(), ops.end(), GET_RSSI_INST);
  ASSERT_TRUE(tune != ops.end() && rx != ops.end() && read != ops.end());
  EXPECT_LT(tune, rx);
  EXPECT_LT(rx, read) << "the level is read after the chip listens on the new frequency";
}

TEST_F(Sx1262PortTest, ARequestRightAfterASendWithThenRxWaitsForThePostTransmissionSettle) {
  radio.transmit(tx_request(8, true));
  radio.poll();
  spi.irq(m::IRQ_TX_DONE);
  spi.edges.push_back(9000);
  platform.now_ = 9000;
  radio.poll();  // the frame is out: the chip listens again
  radio.request_rssi();
  spi.reply(GET_RSSI_INST, {0, 0, 120});
  platform.now_ = 9000 + m::POST_TX_SETTLE_US - 1;
  radio.poll();
  EXPECT_TRUE(events.readings.empty()) << "the PA is still ramping down";
  platform.now_ = 9000 + m::POST_TX_SETTLE_US;
  radio.poll();
  EXPECT_EQ(events.readings, std::vector<int8_t>{-60});
}

TEST_F(Sx1262PortTest, ARequestDuringAFrameIsAnsweredDuringIt) {
  start_rx();
  spi.irq(m::IRQ_PREAMBLE_DETECTED | m::IRQ_SYNC_WORD_VALID);
  spi.edges.push_back(2000);
  platform.now_ = 2000;
  radio.poll();  // a frame is arriving
  spi.reply(GET_RSSI_INST, {0, 0, 90});
  radio.request_rssi();
  platform.now_ = 2000 + RSSI_READY_US;
  radio.poll();
  EXPECT_EQ(events.readings, std::vector<int8_t>{-45}) << "a long frame does not hold the reply back";
}

TEST_F(Sx1262PortTest, AReceptionLongerThanHalfTheClockWrapStillAnswersAtOnce) {
  platform.now_ = 1000;
  start_rx();
  // The main loop polls all along; three passes stand for it, each less than half the wrap after the one before.
  for (uint32_t t : {1000000000U, 2000000000U, 3000000000U}) {
    platform.now_ = t;
    radio.poll();
  }
  spi.reply(GET_RSSI_INST, {0, 0, 120});
  radio.request_rssi();
  radio.poll();
  EXPECT_EQ(events.readings, std::vector<int8_t>{-60}) << "the receiver listened all along: the reading is due";
}

TEST_F(Sx1262PortTest, AReadingThatIsOpenAcrossTheClockWrapIsAnsweredWhenTheReceiverHasSettled) {
  platform.now_ = 0xFFFFFFF0U;  // the receiver starts 16 µs before the wrap, so its settle ends after it
  start_rx();
  radio.request_rssi();
  spi.reply(GET_RSSI_INST, {0, 0, 120});
  platform.now_ = 0xFFFFFFF0U + RSSI_READY_US - 1;  // just before the mark, past the wrap
  radio.poll();
  EXPECT_TRUE(events.readings.empty());
  platform.now_ = 0xFFFFFFF0U + RSSI_READY_US;
  radio.poll();
  EXPECT_EQ(events.readings, std::vector<int8_t>{-60});
}

TEST_F(Sx1262PortTest, AnIdleReceiverTakesNoReading) {
  start_rx();
  radio.request_rssi();
  radio.idle();
  spi.clear_log();
  platform.now_ = 10000000;
  radio.poll();
  radio.poll();
  EXPECT_TRUE(events.readings.empty());
  EXPECT_TRUE(spi.frames_with(GET_RSSI_INST).empty());
}

TEST_F(Sx1262PortTest, AReadingTheChipCannotGiveIsAFaultNotALevel) {
  start_rx();
  radio.request_rssi();
  platform.now_ = RSSI_READY_US;
  spi.busy_stuck = true;
  radio.poll();
  EXPECT_TRUE(events.readings.empty());
  EXPECT_EQ(events.faults, (std::vector<uint16_t>{kite::ports::sx1262::fault::BUSY_TIMEOUT}));
}

TEST_F(Sx1262PortTest, AReadingAskedOfAFaultedRadioIsAnsweredWithTheFault) {
  start_rx();
  platform.now_ = RSSI_READY_US;
  spi.busy_stuck = true;
  radio.request_rssi();
  radio.poll();  // the fault
  spi.busy_stuck = false;
  radio.receive(CH3);  // ignored by the faulted port, while the core counts the radio as receiving
  radio.request_rssi();
  radio.poll();
  EXPECT_TRUE(events.readings.empty());
  EXPECT_EQ(events.faults,
            (std::vector<uint16_t>{kite::ports::sx1262::fault::BUSY_TIMEOUT, kite::ports::sx1262::fault::BUSY_TIMEOUT}))
      << "a reading that is never answered would hold every command of the link";
}

// === Transmitting ===

TEST_F(Sx1262PortTest, ATransmissionOfAnEightByteAndAThousandByteWakeUpCountsThePreambleInBits) {
  radio.transmit(tx_request(8));
  radio.poll();
  const auto first = spi.frames_with(SET_PACKET_PARAMS);
  ASSERT_FALSE(first.empty());
  EXPECT_EQ(first.back(), (Bytes{SET_PACKET_PARAMS, 0x00, 0x40, 0x04, 0x18, 0x00, 0x00, 16, 0x01, 0x00}));  // 64 bits
  spi.edges.push_back(300000);
  spi.irq(m::IRQ_TX_DONE);
  radio.poll();
  spi.clear_log();
  radio.transmit(tx_request(1024));
  radio.poll();
  EXPECT_EQ(spi.frames_with(SET_PACKET_PARAMS).back(),
            (Bytes{SET_PACKET_PARAMS, 0x20, 0x00, 0x04, 0x18, 0x00, 0x00, 16, 0x01, 0x00}));  // 8192 bits, not 1024
}

TEST_F(Sx1262PortTest, ATransmissionRunsTheSequenceOfTheDatasheetAndTheModulationErratum) {
  spi.reply(READ_REGISTER, {0, 0, 0, 0, 0x01});  // the register as the chip has it
  radio.transmit(tx_request(8));
  radio.poll();
  const auto frames = spi.frames();
  const Bytes opcodes = spi.opcodes();
  EXPECT_EQ(opcodes, (Bytes{SET_MODULATION, WRITE_REGISTER, SET_PACKET_PARAMS, SET_RF_FREQUENCY, SET_TX_PARAMS,
                            SET_PACKET_PARAMS, WRITE_BUFFER, READ_REGISTER, WRITE_REGISTER, CLEAR_IRQ, SET_TX}));
  EXPECT_EQ(frames[4], (Bytes{SET_TX_PARAMS, 14, 0x04}));  // 14 dBm, 200 µs ramp
  Bytes buffer{WRITE_BUFFER, 0x00};
  buffer.insert(buffer.end(), 16, 0xA0);
  EXPECT_EQ(frames[6], buffer);
  EXPECT_EQ(frames[7], (Bytes{READ_REGISTER, 0x08, 0x89, 0, 0}));
  EXPECT_EQ(frames[8], (Bytes{WRITE_REGISTER, 0x08, 0x89, 0x05}));  // bit 2 set, the rest kept
  EXPECT_EQ(frames[10], (Bytes{SET_TX, 0, 0, 0}));
  EXPECT_FALSE(spi.log[static_cast<size_t>(index_of(Kind::TRANSFER, SET_TX))].bytes.empty());
}

TEST_F(Sx1262PortTest, TheTxPowerIsOnlySentAgainWhenItChanged) {
  radio.transmit(tx_request(8));
  radio.poll();
  spi.edges.push_back(300000);
  spi.irq(m::IRQ_TX_DONE);
  radio.poll();
  spi.clear_log();
  radio.transmit(tx_request(8));
  radio.poll();
  EXPECT_TRUE(spi.frames_with(SET_TX_PARAMS).empty());
  EXPECT_EQ(radio.set_tx_power(100), 22);
  spi.edges.push_back(600000);
  radio.poll();
  radio.transmit(tx_request(8));
  radio.poll();
  EXPECT_EQ(spi.frames_with(SET_TX_PARAMS).back(), (Bytes{SET_TX_PARAMS, 22, 0x04}));
}

TEST_F(Sx1262PortTest, TxDoneBecomesOnTxFrameDoneWithTheStartTakenFromWhenSetTxCompleted) {
  platform.now_ = 123456;
  radio.transmit(tx_request(1024));
  radio.poll();
  spi.irq(m::IRQ_TX_DONE);
  spi.edges.push_back(500000);
  radio.poll();
  ASSERT_EQ(events.done.size(), 1U);
  EXPECT_EQ(events.done[0].second, 500000U);
  EXPECT_EQ(events.done[0].first,
            123456U + m::RAMP_UP_US);  // not end - airtime: the chip's own time shows in the difference
}

TEST_F(Sx1262PortTest, WithThenRxTheChipListensAgainOnTheSameFrequencyAndTakesNoIntentDuringThePostTxSettle) {
  radio.transmit(tx_request(8, true));
  radio.poll();
  spi.clear_log();
  spi.irq(m::IRQ_TX_DONE);
  platform.now_ = 10000;
  spi.edges.push_back(9000);
  radio.poll();
  EXPECT_EQ(spi.opcodes().back(), SET_RX);  // back in RX by itself
  EXPECT_GE(rf_enable_on_index(), 0);
  ASSERT_EQ(events.done.size(), 1U);
  spi.clear_log();
  radio.receive(CH3);
  radio.poll();
  EXPECT_TRUE(spi.log.empty());  // the receiver is not trusted yet
  platform.now_ = 10000 + m::POST_TX_SETTLE_US;
  radio.poll();
  EXPECT_FALSE(spi.log.empty());
}

TEST_F(Sx1262PortTest, WithoutThenRxTheChipIsLeftInStandbyByItsFallbackMode) {
  radio.transmit(tx_request(8, false));
  radio.poll();
  spi.clear_log();
  spi.irq(m::IRQ_TX_DONE);
  spi.edges.push_back(9000);
  radio.poll();
  EXPECT_TRUE(spi.frames_with(SET_RX).empty());
}

TEST_F(Sx1262PortTest, TheTransmissionIsNeverReplacedByAnIntent) {
  radio.transmit(tx_request(8));
  radio.receive(CH3);  // arrives while the transmission waits for its turn
  radio.poll();
  EXPECT_EQ(spi.frames_with(SET_TX).size(), 1U);
  EXPECT_TRUE(spi.frames_with(SET_RX).empty());
}

// === Clear-channel check ===

TEST_F(Sx1262PortTest, TheClearChannelCheckListensForTheSettleAndThenReadsTheLevel) {
  platform.now_ = 1000;
  radio.transmit(tx_request(8, false, true));
  radio.poll();
  EXPECT_EQ(spi.opcodes().back(), SET_RX);
  EXPECT_TRUE(spi.frames_with(SET_TX).empty());
  spi.clear_log();
  platform.now_ = 1000 + m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US - 1;
  radio.poll();
  EXPECT_TRUE(spi.log.empty());           // not due yet
  spi.reply(GET_RSSI_INST, {0, 0, 200});  // -100 dBm: clear
  platform.now_ = 1000 + m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US;
  radio.poll();
  EXPECT_EQ(spi.frames_with(GET_RSSI_INST).size(), 1U);
  EXPECT_EQ(spi.frames_with(SET_TX).size(), 1U);  // clear: on to the transmission
  EXPECT_TRUE(events.busy.empty());
}

TEST_F(Sx1262PortTest, ABusyChannelIsReportedAndTheChipStandsDownWithoutThenRx) {
  radio.transmit(tx_request(8, false, true));
  radio.poll();
  spi.clear_log();
  spi.reply(GET_RSSI_INST, {0, 0, 120});  // -60 dBm, above the -90 dBm threshold
  platform.now_ += m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US;
  radio.poll();
  EXPECT_EQ(events.busy, (std::vector<int8_t>{-60}));
  EXPECT_TRUE(spi.frames_with(SET_TX).empty());
  EXPECT_EQ(spi.opcodes().back(), SET_STANDBY);
}

TEST_F(Sx1262PortTest, ABusyChannelWithThenRxLeavesTheChipReceivingOnTheFrequency) {
  radio.transmit(tx_request(8, true, true));
  radio.poll();
  spi.clear_log();
  spi.reply(GET_RSSI_INST, {0, 0, 120});
  platform.now_ += m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US;
  radio.poll();
  EXPECT_EQ(events.busy, (std::vector<int8_t>{-60}));
  EXPECT_TRUE(spi.frames_with(SET_STANDBY).empty());  // it keeps listening where it was
  radio.request_rssi();
  radio.poll();
  EXPECT_EQ(events.readings, std::vector<int8_t>{-60});
}

TEST_F(Sx1262PortTest, TheLevelAtTheThresholdIsBusy) {
  radio.transmit(tx_request(8, false, true));
  radio.poll();
  spi.reply(GET_RSSI_INST, {0, 0, 180});  // exactly -90 dBm
  platform.now_ += m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US;
  radio.poll();
  EXPECT_EQ(events.busy, (std::vector<int8_t>{-90}));
}

// === Faults ===

TEST_F(Sx1262PortTest, ABusyTimeoutDuringAnIntentIsOneFaultAndTheRadioGoesQuiet) {
  spi.busy_stuck = true;
  radio.receive(CH2);
  radio.poll();
  EXPECT_EQ(events.faults, (std::vector<uint16_t>{kite::ports::sx1262::fault::BUSY_TIMEOUT}));
  spi.busy_stuck = false;
  spi.clear_log();
  radio.receive(CH3);
  radio.poll();
  EXPECT_TRUE(spi.frames().empty());  // the radio ignores everything now
  EXPECT_EQ(events.faults.size(), 1U);
}

TEST_F(Sx1262PortTest, AFaultCancelsAPendingTransmission) {
  radio.transmit(tx_request(8));
  spi.busy_stuck = true;
  radio.poll();
  EXPECT_EQ(events.faults.size(), 1U);
  EXPECT_TRUE(spi.frames_with(SET_TX).empty());
}

TEST_F(Sx1262PortTest, WithoutACoreAttachedAFaultIsStillNotACrash) {
  RadioSx1262 alone{spi, platform, Board{}};
  spi.busy_stuck = true;
  EXPECT_FALSE(alone.init());
}

// === A transmission that never finishes ===

TEST_F(Sx1262PortTest, ATransmissionThatIsOverdueAndNotInTheIrqWordIsATxTimeout) {
  radio.transmit(tx_request(1024));
  radio.poll();
  platform.now_ = 400000;  // past the 218 ms frame and the guard
  spi.irq(0);
  radio.poll();
  EXPECT_EQ(events.faults, (std::vector<uint16_t>{kite::ports::sx1262::fault::TX_TIMEOUT}));
  EXPECT_TRUE(events.done.empty());
}

TEST_F(Sx1262PortTest, ATransmissionThatTheChipFinishedWithNoEdgeOnDio1IsASilentLine) {
  radio.transmit(tx_request(1024));
  radio.poll();
  platform.now_ = 400000;
  spi.irq(m::IRQ_TX_DONE);  // the chip says it is done, DIO1 never told the port
  radio.poll();
  EXPECT_EQ(events.faults, (std::vector<uint16_t>{kite::ports::sx1262::fault::DIO1_SILENT}));
}

TEST_F(Sx1262PortTest, ATransmissionInsideItsDeadlineIsLeftAlone) {
  radio.transmit(tx_request(1024));
  radio.poll();
  platform.now_ = 200000;  // the frame is still on air
  spi.clear_log();
  radio.poll();
  EXPECT_TRUE(events.faults.empty());
  EXPECT_TRUE(spi.frames().empty());  // and the port did not even ask the chip
  spi.irq(m::IRQ_TX_DONE);
  spi.edges.push_back(220000);
  platform.now_ = 220000;
  radio.poll();
  EXPECT_EQ(events.done.size(), 1U);
  EXPECT_TRUE(events.faults.empty());
}

TEST_F(Sx1262PortTest, AnOverdueTransmissionStopsTheRadioAndTheCoreHearsOneFault) {
  radio.transmit(tx_request(8));
  radio.poll();
  platform.now_ = 100000;
  spi.irq(0);
  radio.poll();
  radio.poll();
  EXPECT_EQ(events.faults.size(), 1U);
}

// === A bus that fails at every step ===

/// Runs @p scenario on a fresh rig that fails its @c n-th transfer and every one after it, for n = 0, 1, 2 …,
/// until a run completes without a fault. Each failing run must report exactly one fault, make no transfer inside
/// a critical section, and leave the port inert: a later poll() clocks nothing out. Together the runs take every
/// error path of the sequences the scenario goes through.
/// @return how many transfers the scenario makes when the bus never fails.
template<class Scenario> size_t sweep_bus_failures(Scenario scenario) {
  for (size_t n = 0; n < 400; n++) {
    PortRig rig;
    EXPECT_TRUE(rig.configure());
    rig.spi.transfers_before_busy = n;
    scenario(rig);
    EXPECT_FALSE(rig.spi.transfer_in_critical_section) << "transfer " << n;
    if (rig.events.faults.empty())
      return n;
    EXPECT_EQ(rig.events.faults, (std::vector<uint16_t>{kite::ports::sx1262::fault::BUSY_TIMEOUT})) << "transfer " << n;
    const size_t log_size = rig.spi.log.size();
    rig.radio.receive(CH3);
    rig.radio.poll();
    EXPECT_EQ(rig.spi.log.size(), log_size) << "a faulted port made a transfer after transfer " << n;
  }
  ADD_FAILURE() << "the scenario never completed";
  return 0;
}

TEST(Sx1262PortFaults, TheStartUpSurvivesABusFailureAtEveryTransfer) {
  const size_t transfers = sweep_bus_failures([](PortRig &rig) { rig.radio.init(); });
  EXPECT_EQ(transfers, 17U);  // the start-up's transfers, as the datasheet-order test above lists them
}

TEST(Sx1262PortFaults, AReceiveAndAReadingSurviveABusFailureAtEveryTransfer) {
  sweep_bus_failures([](PortRig &rig) {
    rig.radio.receive(CH2);
    rig.radio.request_rssi();  // asked with the retune, as the core does for `rx_on` and `get_rssi` in one pass
    rig.radio.poll();
    rig.platform.now_ = 10000000;  // long enough for the receiver to settle
    rig.radio.poll();
    rig.radio.idle();
    rig.radio.poll();
  });
}

TEST(Sx1262PortFaults, AReceivedFrameSurvivesABusFailureAtEveryTransfer) {
  sweep_bus_failures([](PortRig &rig) {
    rig.radio.receive(CH2);
    rig.radio.poll();
    rig.spi.irq(m::IRQ_PREAMBLE_DETECTED);
    rig.spi.edges.push_back(1000);
    rig.radio.poll();
    rig.spi.irq(m::IRQ_SYNC_WORD_VALID);
    rig.spi.edges.push_back(3000);
    rig.radio.poll();
    rig.spi.irq(m::IRQ_RX_DONE);
    rig.spi.edges.push_back(13000);
    rig.radio.poll();
  });
}

TEST(Sx1262PortFaults, ATransmissionSurvivesABusFailureAtEveryTransfer) {
  sweep_bus_failures([](PortRig &rig) {
    rig.radio.transmit(rig.tx_request(1024, true));
    rig.radio.poll();
    rig.spi.irq(m::IRQ_TX_DONE);
    rig.spi.edges.push_back(500000);
    rig.platform.now_ = 500000;
    rig.radio.poll();
  });
}

TEST(Sx1262PortFaults, AClearChannelCheckSurvivesABusFailureAtEveryTransfer) {
  for (const int8_t level : {-100, -40}) {  // clear, then busy
    sweep_bus_failures([level](PortRig &rig) {
      rig.spi.reply(GET_RSSI_INST, {0, 0, static_cast<uint8_t>(-2 * level)});
      rig.radio.transmit(rig.tx_request(8, false, true));
      rig.radio.poll();
      rig.platform.now_ = 5000;
      rig.radio.poll();
      rig.spi.irq(m::IRQ_TX_DONE);
      rig.spi.edges.push_back(20000);
      rig.radio.poll();
    });
  }
}

TEST(Sx1262PortFaults, TheStartUpLadderSurvivesABusFailureAfterATcxoThatWasNotUp) {
  sweep_bus_failures([](PortRig &rig) {
    rig.spi.reply_once(GET_DEVICE_ERRORS, {0, 0, 0x00, 0x20});  // XOSC start error: the next delay is tried
    rig.radio.init();
  });
}

TEST(Sx1262PortFaults, ModemParamsTheChipCannotTakeAreRefusedBeforeAnythingIsProgrammed) {
  PortRig rig;
  ASSERT_TRUE(rig.configure());
  hal::GfskConfig odd = io868::modem();
  odd.preamble_detect_bits = 12;  // not a whole number of detector bytes: the packet params refuse it
  hal::GfskConfig applied;
  EXPECT_FALSE(rig.radio.check_gfsk(odd, applied)) << "nothing accepted by check_gfsk() can fail later";
}

TEST(Sx1262PortFaults, ModemParamsStoredWithoutACheckAreAFaultNotAnAbort) {
  PortRig rig;
  ASSERT_TRUE(rig.configure());
  hal::GfskConfig odd = io868::modem();
  odd.preamble_detect_bits = 12;
  rig.radio.set_gfsk(odd);  // the backstop for a caller that skipped check_gfsk()
  rig.radio.receive(CH2);
  rig.radio.poll();
  EXPECT_EQ(rig.events.faults, (std::vector<uint16_t>{kite::ports::sx1262::fault::BAD_PARAMS}));
}

TEST(Sx1262PortFaults, APreambleLongerThanTheChipCountsIsAFaultNotATransmission) {
  PortRig rig;
  ASSERT_TRUE(rig.configure());
  rig.radio.transmit(rig.tx_request(9000));
  rig.radio.poll();
  EXPECT_EQ(rig.events.faults, (std::vector<uint16_t>{kite::ports::sx1262::fault::BAD_PARAMS}));
  EXPECT_TRUE(rig.spi.frames_with(SET_TX).empty());
}

TEST(Sx1262PortFaults, APortWithNoCoreAttachedDropsEveryEventWithoutHarm) {
  PortRig rig;
  ASSERT_TRUE(rig.configure(false));
  rig.radio.receive(CH2);
  rig.radio.poll();
  rig.spi.irq(m::IRQ_PREAMBLE_DETECTED);
  rig.spi.edges.push_back(1000);
  rig.radio.poll();
  rig.spi.irq(m::IRQ_SYNC_WORD_VALID);
  rig.spi.edges.push_back(3000);
  rig.radio.poll();
  rig.spi.irq(m::IRQ_RX_DONE);
  rig.spi.edges.push_back(13000);
  rig.radio.poll();
  rig.radio.transmit(rig.tx_request(8, true, true));
  rig.spi.reply(GET_RSSI_INST, {0, 0, 200});
  rig.platform.now_ = 20000;
  rig.radio.poll();
  rig.platform.now_ = 30000;
  rig.radio.poll();
  rig.spi.irq(m::IRQ_TX_DONE);
  rig.spi.edges.push_back(40000);
  rig.radio.poll();
  rig.spi.reply(GET_RSSI_INST, {0, 0, 40});  // busy: the refusal has nobody to go to either
  rig.radio.transmit(rig.tx_request(8, false, true));
  rig.platform.now_ = 90000;
  rig.radio.poll();
  rig.platform.now_ = 100000;
  rig.radio.poll();
  EXPECT_TRUE(rig.events.ends.empty());
  EXPECT_TRUE(rig.events.done.empty());
  EXPECT_TRUE(rig.events.faults.empty());
}

}  // namespace
