/// @file whitebox_test.cpp
/// @brief What the conformance checks cannot observe, on the running simulator: timers due in the same
/// µs, the drift of a 512-slot strobe at nanosecond resolution against the air, the airtime of the
/// longest `gfsk_raw` preamble, a `gfsk_raw` scan at every phase, and the accounting of what the event
/// queue dropped against what it delivered.
/// @ingroup kite_tests

#include "sim/sim_device.h"

#include "core/profile_802154.h"
#include "core/profile_gfsk.h"
#include "models/nrf52840_802154.h"
#include "models/sx1262_gfsk.h"
#include "support/wire.h"

#include "support/io868.h"

#include <gtest/gtest.h>

#include <cmath>

namespace {

using namespace kite::sim;
using namespace kite::test;
namespace codec = kite::codec;
using ::bridle::ErrorCode;
using ::bridle::MsgType;

constexpr uint32_t CH15 = 2425000000U;
constexpr uint32_t CH20 = 2450000000U;
constexpr uint32_t CH25 = 2475000000U;

/// The four bytes of @p value, low byte first, as a list of frequencies carries them.
std::vector<uint8_t> le32(uint32_t value) {
  return {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value >> 16),
          static_cast<uint8_t>(value >> 24)};
}

/// A device with the 802.15.4 radio configured as Home IO Control does, link 0 the host link, and
/// helpers to speak to it and read what it wrote.
class WhiteBox : public ::testing::Test {
 public:
  SimDevice device;
  uint8_t next_seq{1};
  std::vector<Wire> received;  ///< Every message read from link 0, oldest first.

  void SetUp() override {
    send(MsgType::HELLO);
    send_raw(MsgType::SET_PARAMS, {0, 0x04, 1, 0, 0x01, 1, 0x56});  // phy_profile 802.15.4, sfd 0x56
    settle(10);
  }

  uint8_t send_raw(MsgType type, const std::vector<uint8_t> &body) {
    const uint8_t seq = next_seq++;
    device.link(0).inject(frame(static_cast<uint8_t>(type), seq, body));
    device.poll();
    return seq;
  }
  uint8_t send(MsgType type) { return send_raw(type, {}); }
  template<class Fields> uint8_t send(MsgType type, const Fields &fields) {
    const uint8_t seq = next_seq++;
    device.link(0).inject(frame_of(type, seq, fields));
    device.poll();
    return seq;
  }
  /// Lets @p us pass and reads link 0.
  void settle(uint64_t us) {
    device.clock().advance(us);
    take();
  }
  void take() {
    std::vector<uint8_t> stream;
    for (const auto &chunk : device.link(0).take_output())
      stream.insert(stream.end(), chunk.bytes.begin(), chunk.bytes.end());
    for (auto &w : read_messages(stream))
      received.push_back(std::move(w));
  }
  /// Received messages of @p type since the start.
  std::vector<Wire> of(MsgType type) const {
    std::vector<Wire> out;
    for (const Wire &w : received) {
      if (w.msg_type == static_cast<uint8_t>(type))
        out.push_back(w);
    }
    return out;
  }
  /// The frame events the device dropped, as the `rx_overflow` events received since the start report them.
  uint32_t overflow_dropped() const {
    uint32_t dropped = 0;
    for (const Wire &w : of(MsgType::RX_OVERFLOW)) {
      codec::RxOverflow o;
      EXPECT_TRUE(decode_body(w, o));
      dropped += o.dropped;
    }
    return dropped;
  }
  /// Counter @p index (the `.ksy` `stats` order: 0 `rx_ok`, 3 `rx_overflow`, 8 `log_dropped`) of the @p nth
  /// `stats` reply received; 0 with a test failure when there is no such reply or counter.
  uint32_t stats_counter(size_t nth, uint8_t index) const {
    const auto replies = of(MsgType::STATS);
    codec::Stats stats;
    if (nth >= replies.size() || !decode_body(replies[nth], stats) || index >= stats.num_counters) {
      ADD_FAILURE() << "no stats reply " << nth << " with counter " << static_cast<int>(index);
      return 0;
    }
    return stats.counter(index);
  }
  /// Receives on @p freq (an `rx_on`, which carries the frequency).
  void rx_on(uint32_t freq) { send(MsgType::RX_ON, codec::RxOn{0, freq, 0}); }
  void enable(uint8_t mask) {
    send_raw(MsgType::SET_PARAMS, {0xFF, static_cast<uint8_t>(::bridle::ParamId::EVENT_MASK), 1, mask});
    settle(1);
  }
  /// Energy on @p freq from now on for @p us: maximum-length frames back to back, as a busy neighbour sends.
  void carrier(uint32_t freq, uint64_t us) {
    const uint64_t end = device.clock().now_us() + us;
    for (uint64_t at = device.clock().now_us(); at < end;) {
      const SimAir::Frame f = SimAir::peer_frame(freq, at, std::vector<uint8_t>(125, 0xA5));
      device.air().add_frame(f);
      at = f.end_us;
    }
  }
};

// === Signal readings (spec §3.1 get_rssi) ===

TEST_F(WhiteBox, AGetRssiRightAfterARetuneIsAnsweredOnceTheReceiverListensWithTheLevelOfTheNewFrequency) {
  carrier(CH25, 100000);
  rx_on(CH20);
  settle(1000);
  rx_on(CH25);  // the retune, and the reading asked for in the same breath
  send(MsgType::GET_RSSI, codec::RadioOnly{0});
  take();
  EXPECT_TRUE(of(MsgType::RSSI).empty()) << "nothing is answered from the level of the old frequency";
  settle(kite::models::nrf52840::RAMP_UP_US + kite::models::nrf52840::RSSI_SETTLE_US - 1);
  EXPECT_TRUE(of(MsgType::RSSI).empty()) << "the receiver listens but its RSSI has not settled";
  settle(1);
  const auto readings = of(MsgType::RSSI);
  ASSERT_EQ(readings.size(), 1U);
  codec::Rssi rssi;
  ASSERT_TRUE(decode_body(readings[0], rssi));
  EXPECT_EQ(rssi.rssi_dbm, -60) << "the carrier on the new frequency";
}

TEST_F(WhiteBox, AReplyNeverOvertakesAnOpenReading) {
  rx_on(CH20);
  settle(1000);
  rx_on(CH25);
  send(MsgType::GET_RSSI, codec::RadioOnly{0});
  send(MsgType::GET_STATS, codec::GetStats{0});  // arrives while the reading is open
  take();
  EXPECT_TRUE(of(MsgType::STATS).empty()) << "the command waits in the link until the reading is answered";
  settle(kite::models::nrf52840::RAMP_UP_US + kite::models::nrf52840::RSSI_SETTLE_US);
  std::vector<uint8_t> order;
  for (const Wire &w : received) {
    if (w.msg_type == static_cast<uint8_t>(MsgType::RSSI) || w.msg_type == static_cast<uint8_t>(MsgType::STATS))
      order.push_back(w.msg_type);
  }
  EXPECT_EQ(order, (std::vector<uint8_t>{static_cast<uint8_t>(MsgType::RSSI), static_cast<uint8_t>(MsgType::STATS)}));
}

TEST_F(WhiteBox, AGetRssiOnAChannelListenedOnForALongTimeReadsTheLevelOfNow) {
  rx_on(CH20);
  settle(500000);
  carrier(CH20, 100000);  // appears long after the receiver started
  send(MsgType::GET_RSSI, codec::RadioOnly{0});
  take();
  const auto readings = of(MsgType::RSSI);
  ASSERT_EQ(readings.size(), 1U) << "a settled receiver answers at once";
  codec::Rssi rssi;
  ASSERT_TRUE(decode_body(readings[0], rssi));
  EXPECT_EQ(rssi.rssi_dbm, -60);
}

TEST_F(WhiteBox, AGetRssiRightAfterASendWithThenRxWaitsForTheReceiver) {
  carrier(CH20, 100000);
  codec::Tx tx;
  tx.radio = 0;
  tx.freq_hz = CH20;
  tx.flags = ::bridle::tx_flags::THEN_RX;
  const std::vector<uint8_t> payload(14, 0xA0);
  tx.payload = payload.data();
  tx.payload_len = static_cast<uint8_t>(payload.size());
  send(MsgType::TX, tx);
  device.clock().advance(5000);
  take();
  ASSERT_EQ(of(MsgType::TX_DONE).size(), 1U);
  send(MsgType::GET_RSSI, codec::RadioOnly{0});
  settle(1000);
  ASSERT_EQ(of(MsgType::RSSI).size(), 1U);
}

// === Timers due in the same µs ===

TEST_F(WhiteBox, AScanHopAndAnRxAbortTimeoutDueInTheSameMicrosecondLeaveTheRadioHeld) {
  enable(::bridle::event_mask::RX_ABORT);
  codec::RxScan scan;
  scan.dwell_us = 1000;
  scan.hold_us = 2500;
  scan.num_freqs = 2;
  std::vector<uint8_t> list = le32(CH15);
  const auto second = le32(CH20);
  list.insert(list.end(), second.begin(), second.end());
  scan.freqs = list.data();
  const uint64_t t0 = device.clock().now_us();
  send(MsgType::RX_SCAN, scan);
  // A frame whose PHR promises 2 bytes but never ends: its SFD ends at t0 + 704, and the end timeout,
  // (1 + 2) * 32 + 200 = 296 µs later, falls exactly on the first hop at t0 + 1000.
  SimAir::Frame stub = SimAir::peer_frame(CH15, t0 + 544, {});
  stub.psdu = {0xFF};      // one byte went out...
  stub.announced_len = 2;  // ...of the two the PHR promised: the chip never sees the end
  stub.end_us = t0 + 704 + 64;
  device.air().add_frame(stub);
  settle(999);
  EXPECT_EQ(device.core()->state(0), kite::core::RadioState::RECEIVING);
  settle(1);  // both timers are due now
  // The abort happened (it is reported), and the hold it starts keeps the radio on channel 15.
  const auto aborts = of(MsgType::RX_ABORT);
  ASSERT_EQ(aborts.size(), 1U);
  codec::FrameEvent abort;
  ASSERT_TRUE(decode_body(aborts[0], abort));
  EXPECT_EQ(abort.freq_hz, CH15);
  EXPECT_EQ(abort.code, static_cast<uint8_t>(::bridle::RxAbortReason::NO_END_AFTER_SYNC));
  EXPECT_EQ(device.core()->state(0), kite::core::RadioState::SCAN);
  // No hop until the hold has run out: 2500 µs after the abort at t0 + 1000.
  const uint64_t hold_end = t0 + 1000 + 2500;
  device.clock().advance_to(hold_end - 1);
  EXPECT_EQ(device.core()->state(0), kite::core::RadioState::SCAN);
  const auto &radio = *device.core();
  (void) radio;
  // A frame on channel 20 arriving after the hop would be caught; on 15 it would not.
  device.clock().advance_to(hold_end + 1);
  SimAir::Frame probe = SimAir::peer_frame(CH20, device.clock().now_us() + 100, {1, 2, 3});
  device.air().add_frame(probe);
  device.clock().advance(2000);
  take();
  EXPECT_EQ(of(MsgType::RX_FRAME).size(), 1U);  // the radio hopped to channel 20 after the hold
}

// === The scan against a short wake-up train ===

/// A scan of channels 15, 20 and 25 with a dwell of @p dwell_us, against @p trains short wake-up trains on
/// channel 20 (8 strobe frames 976.6 µs apart and a main frame 1344 µs after the last, as the spec's vector),
/// each at another phase of the scan. @return how many trains the scan did not hear a single frame of.
class WhiteBoxScan : public WhiteBox {
 public:
  int trains_not_heard(uint16_t dwell_us, int trains) {
    codec::RxScan scan;
    scan.dwell_us = dwell_us;
    scan.hold_us = 2500;
    scan.num_freqs = 3;
    std::vector<uint8_t> list = le32(CH15);
    for (const uint32_t f : {CH20, CH25}) {
      const auto bytes = le32(f);
      list.insert(list.end(), bytes.begin(), bytes.end());
    }
    scan.freqs = list.data();
    send(MsgType::RX_SCAN, scan);
    int not_heard = 0;
    for (int train = 0; train < trains; train++) {
      // 40 ms apart plus 7 µs more each time: every phase of the scan cycle comes up, deterministically.
      const uint64_t start = device.clock().now_us() + 40000 + static_cast<uint64_t>(train) * 7;
      for (int k = 0; k < 8; k++) {
        const uint64_t at = start + static_cast<uint64_t>(std::llround(k * 976.5625));
        device.air().add_frame(SimAir::peer_frame(CH20, at, {0, 0, static_cast<uint8_t>(7 - k)}));
      }
      device.air().add_frame(
          SimAir::peer_frame(CH20, start + static_cast<uint64_t>(std::llround(7 * 976.5625 + 1344)), {1, 2, 3}));
      const size_t before = of(MsgType::RX_FRAME).size();
      device.clock().advance_to(start + 20000);
      take();
      not_heard += of(MsgType::RX_FRAME).size() == before ? 1 : 0;
    }
    return not_heard;
  }
};

// The radio needs RX_SYNC_LEAD_US of listening before a frame's SFD ends (a model of the nRF52840's
// receiver, measured on the chip): with a window of 1000 µs against frames 976.6 µs apart, some phases of
// the scan fit no frame's sync, and the next windows (3000 µs later, a shift of 72 µs against the frames)
// are bad too, so some trains are not heard at all. A longer dwell has no such phase.
TEST_F(WhiteBoxScan, ADwellOf1000MicrosecondsMissesSomeShortTrainsEntirely) {
  EXPECT_GT(trains_not_heard(1000, 300), 0);
}

TEST_F(WhiteBoxScan, ADwellOf1500MicrosecondsHearsEveryShortTrain) { EXPECT_EQ(trains_not_heard(1500, 300), 0); }

// === gfsk_raw ===

constexpr uint32_t F868_CH1 = kite::test::io868::CH1;
constexpr uint32_t F868_CH2 = kite::test::io868::CH2;
constexpr uint32_t F868_CH3 = kite::test::io868::CH3;
constexpr uint32_t IO868_BITRATE = kite::test::io868::BITRATE;
const std::vector<uint8_t> &IO868_SYNC = kite::test::io868::sync_word();

/// A device whose `gfsk_raw` radio 1 is set up as Home IO Control sets up an 868 MHz co-processor.
class WhiteBoxGfsk : public WhiteBox {
 public:
  static constexpr uint8_t GFSK = 1;  ///< The gfsk_raw radio.

  /// The `set_params` of vector `set_params_io868` for radio 1 with @p sync_timeout_us, and the event mask.
  void configure_gfsk(uint32_t sync_timeout_us, uint8_t mask) {
    std::vector<uint8_t> body{GFSK, 0x04, 1, 1};  // phy_profile gfsk_raw
    auto param = [&](uint8_t id, std::vector<uint8_t> value) {
      body.push_back(id);
      body.push_back(static_cast<uint8_t>(value.size()));
      body.insert(body.end(), value.begin(), value.end());
    };
    param(0x07, le32(IO868_BITRATE));
    param(0x08, le32(19200));
    param(0x09, le32(117300));
    param(0x0A, {4});
    param(0x0B, IO868_SYNC);
    param(0x0C, {48});
    param(0x0D, {8});
    param(0x0E, le32(sync_timeout_us));
    send_raw(MsgType::SET_PARAMS, body);
    enable(mask);
  }
  /// An `rx_scan` of radio 1 over the three 868 MHz channels with @p dwell_us and no hold.
  void scan_868(uint16_t dwell_us) {
    codec::RxScan scan;
    scan.radio = GFSK;
    scan.dwell_us = dwell_us;
    scan.hold_us = 0;
    scan.num_freqs = 3;
    std::vector<uint8_t> list = le32(F868_CH1);
    for (const uint32_t f : {F868_CH2, F868_CH3}) {
      const auto bytes = le32(f);
      list.insert(list.end(), bytes.begin(), bytes.end());
    }
    scan.freqs = list.data();
    send(MsgType::RX_SCAN, scan);
  }
  /// A complete io frame from a peer: @p preamble bytes of preamble, the sync word and 48 bytes.
  void frame_at(uint32_t freq, uint64_t start, uint16_t preamble) {
    device.air().add_frame(
        SimAir::gfsk_frame(freq, start, IO868_BITRATE, preamble, IO868_SYNC, std::vector<uint8_t>(48, 0xA5)));
  }
};

TEST_F(WhiteBoxGfsk, AScanHopAndASyncTimeoutDueInTheSameMicrosecondLeaveTheRadioScanning) {
  // A 12-byte preamble (2.5 ms) with no sync word, 500 µs after the scan starts on 868.25 MHz: the detector
  // fires 208 µs after the frame began, at t0 + 708, and the sync timeout of 1992 µs falls exactly on the
  // scan's first hop at t0 + 2700.
  configure_gfsk(1992, ::bridle::event_mask::RX_ABORT | ::bridle::event_mask::RX_START);
  const uint64_t t0 = device.clock().now_us();
  scan_868(2700);
  device.air().add_frame(SimAir::gfsk_frame(F868_CH1, t0 + 500, IO868_BITRATE, 12, {}, {}));
  device.clock().advance_to(t0 + 2699);
  take();
  EXPECT_EQ(device.core()->state(GFSK), kite::core::RadioState::RECEIVING);
  device.clock().advance_to(t0 + 2700);
  take();
  const auto aborts = of(MsgType::RX_ABORT);
  ASSERT_EQ(aborts.size(), 1U);
  codec::FrameEvent abort;
  ASSERT_TRUE(decode_body(aborts[0], abort));
  EXPECT_EQ(abort.code, static_cast<uint8_t>(::bridle::RxAbortReason::NO_SYNC_AFTER_PREAMBLE));
  EXPECT_EQ(abort.freq_hz, F868_CH1);
  EXPECT_EQ(of(MsgType::RX_START).size(), 1U);  // one preamble, however the two timers were ordered
  EXPECT_EQ(device.core()->state(GFSK), kite::core::RadioState::SCAN);
  // The scan is not stuck: a long-preamble frame on the second channel is caught (with a timeout that outlasts
  // its preamble, which the 1992 µs above does not).
  std::vector<uint8_t> timeout{GFSK, 0x0E, 4};
  const auto longer = le32(250000);
  timeout.insert(timeout.end(), longer.begin(), longer.end());
  send_raw(MsgType::SET_PARAMS, timeout);
  frame_at(F868_CH2, device.clock().now_us() + 20000, 1024);
  device.clock().advance(400000);
  take();
  ASSERT_EQ(of(MsgType::RX_FRAME).size(), 1U);
  codec::RxFrame rx;
  ASSERT_TRUE(decode_body(of(MsgType::RX_FRAME)[0], rx));
  EXPECT_EQ(rx.freq_hz, F868_CH2);
  EXPECT_EQ(of(MsgType::RX_ABORT).size(), 1U);
}

TEST_F(WhiteBoxGfsk, A4096BytePreambleHasItsFullAirtimeWithoutOverflowingThirtyTwoBits) {
  configure_gfsk(0, 0);
  codec::Tx tx;
  tx.radio = GFSK;
  tx.freq_hz = F868_CH2;
  tx.preamble_bytes = 4096;
  const std::vector<uint8_t> payload(16, 0xA0);
  tx.payload = payload.data();
  tx.payload_len = static_cast<uint8_t>(payload.size());
  send(MsgType::TX, tx);
  device.clock().advance(1500000);
  take();
  ASSERT_EQ(of(MsgType::TX_DONE).size(), 1U);
  codec::TxDone done;
  ASSERT_TRUE(decode_body(of(MsgType::TX_DONE)[0], done));
  const uint32_t expected = kite::core::gfsk::airtime_us(4096, 3, 16, IO868_BITRATE);
  EXPECT_EQ(done.t_main_end_us - done.t_main_start_us, expected);
  EXPECT_EQ(expected, 857292U);  // 4115 bytes at 38.4 kb/s
  // The same product in 32 bits (4115 · 8 · 10^6 does not fit) would be a different, much shorter, time.
  const auto wrapped = static_cast<uint32_t>(4115U * 8U * 1000000U) / IO868_BITRATE;
  EXPECT_NE(wrapped, expected);
  ASSERT_EQ(device.air().device_frames().size(), 1U);
  const SimAir::Frame &on_air = device.air().device_frames()[0];
  EXPECT_EQ(on_air.end_us - on_air.start_us, expected);
  EXPECT_EQ(on_air.preamble_bytes, 4096);
}

TEST_F(WhiteBoxGfsk, AScanOf2700MicrosecondsHearsEveryOneOfAHundredPreamblesAtRandomPhase) {
  configure_gfsk(250000, 0);
  scan_868(2700);
  uint32_t lcg = 0x5EED;
  const uint32_t freqs[3] = {F868_CH1, F868_CH2, F868_CH3};
  size_t heard = 0;
  for (int trial = 0; trial < 100; trial++) {
    lcg = lcg * 1103515245U + 12345U;
    const uint64_t phase = (lcg >> 8) % (3 * 2700);  // any point of the 8.1 ms scan cycle
    const uint64_t start = device.clock().now_us() + 1000 + phase;
    frame_at(freqs[trial % 3], start, 1024);
    device.clock().advance_to(start +
                              240000);  // the frame ends 224 ms after it starts, and the rx_frame follows at once
    take();
    heard = of(MsgType::RX_FRAME).size();
    ASSERT_EQ(heard, static_cast<size_t>(trial + 1)) << "trial " << trial << " at phase " << phase;
  }
  EXPECT_EQ(heard, 100U);
}

// === The strobe against the air ===

/// A `tx` of @p payload behind @p strobe on channel 20.
static codec::Tx strobe_tx(const codec::Strobe &strobe, const uint8_t *payload, uint8_t payload_len) {
  codec::Tx tx;
  tx.freq_hz = CH20;
  tx.flags = ::bridle::tx_flags::HAS_STROBE;
  tx.strobe = strobe;
  tx.payload = payload;
  tx.payload_len = payload_len;
  return tx;
}

TEST_F(WhiteBox, TheLongIoWakeTrainGoesOutAsTheVectorSaysOnTheAir) {
  const uint8_t frame_bytes[3] = {0, 0, 0};
  const uint8_t payload[14] = {0x01, 0x69, 0x6F, 0x0A, 0x00, 0xFE, 0xDC, 0xBA, 0x12, 0x34, 0x56, 0x00, 0x01, 0x03};
  const codec::Strobe train = kite::test::io_long_strobe();
  codec::Tx tx =
      strobe_tx(kite::test::io_strobe(train.count, frame_bytes, sizeof(frame_bytes)), payload, sizeof(payload));
  send(MsgType::TX, tx);
  settle(700000);
  const auto &frames = device.air().device_frames();
  ASSERT_EQ(frames.size(), static_cast<size_t>(train.count) + 1U);
  for (size_t k = 1; k < train.count; k++)
    ASSERT_EQ(frames[k].start_us - frames[k - 1].start_us, train.period_ns / 1000U) << "slot " << k;
  EXPECT_EQ(frames[train.count].start_us - frames[train.count - 1].start_us, train.main_gap_ns / 1000U);
  const auto done = of(MsgType::TX_DONE);
  ASSERT_EQ(done.size(), 1U);
  codec::TxDone d;
  ASSERT_TRUE(decode_body(done[0], d));
  EXPECT_EQ(d.strobe_sent, train.count);
  EXPECT_EQ(d.strobe_late, 0U);
}

TEST_F(WhiteBox, EverySlotOfALongStrobeWithAFractionalPeriodIsWithinHalfAMicrosecondOfItsNanosecondTime) {
  const uint8_t frame_bytes[3] = {0, 0, 0};
  const uint8_t payload[14] = {0x01, 0x69, 0x6F, 0x0A, 0x00, 0xFE, 0xDC, 0xBA, 0x12, 0x34, 0x56, 0x00, 0x01, 0x03};
  const codec::Tx tx =
      strobe_tx(kite::test::fractional_period_strobe(512, frame_bytes, sizeof(frame_bytes)), payload, sizeof(payload));
  const uint64_t t0 = device.clock().now_us();
  send(MsgType::TX, tx);
  settle(700000);
  const auto &frames = device.air().device_frames();
  ASSERT_EQ(frames.size(), 513U);
  const double main_start = static_cast<double>(frames[512].start_us);
  for (size_t k = 0; k < 512; k++) {
    // T_main - main_gap - (511 - k) * period, all in exact nanoseconds, as a real number of µs.
    const double nominal = main_start - tx.strobe.main_gap_ns / 1000.0 - (511 - k) * tx.strobe.period_ns / 1000.0;
    ASSERT_LE(std::fabs(static_cast<double>(frames[k].start_us) - nominal), 0.5) << "slot " << k;
  }
  EXPECT_GE(frames[0].start_us, t0);
  EXPECT_LE(frames[0].start_us - t0, 1000U);  // the start-latency bound
  const auto done = of(MsgType::TX_DONE);
  ASSERT_EQ(done.size(), 1U);
  codec::TxDone d;
  ASSERT_TRUE(decode_body(done[0], d));
  EXPECT_EQ((d.strobe_sent), 512U);
  EXPECT_EQ(d.strobe_late, 0U);
}

// === A transmission is not cut short ===

TEST_F(WhiteBox, AParamThatArrivesDuringATransmissionIsRadioBusyAndTheTxStillGetsItsTxDone) {
  codec::Tx tx;
  tx.freq_hz = CH20;
  tx.flags = ::bridle::tx_flags::HAS_STROBE;
  const uint8_t frame_bytes[3] = {0, 0, 0};
  tx.strobe = kite::test::io_strobe(64, frame_bytes, sizeof(frame_bytes));
  const uint8_t payload[3] = {1, 2, 3};
  tx.payload = payload;
  tx.payload_len = sizeof(payload);
  const uint8_t tx_seq = send(MsgType::TX, tx);
  settle(20000);  // well inside the strobe
  const uint8_t params_seq =
      send_raw(MsgType::SET_PARAMS, {0, static_cast<uint8_t>(::bridle::ParamId::PHY_PROFILE), 1, 0});
  settle(200000);
  std::vector<uint8_t> refused;
  for (const Wire &w : of(MsgType::ERROR)) {
    codec::Error e;
    ASSERT_TRUE(decode_body(w, e));
    if (e.cmd_seq == params_seq)
      refused.push_back(e.code);
  }
  EXPECT_EQ(refused, std::vector<uint8_t>{static_cast<uint8_t>(ErrorCode::RADIO_BUSY)});
  settle(200000);
  const auto done = of(MsgType::TX_DONE);
  ASSERT_EQ(done.size(), 1U);
  codec::TxDone d;
  ASSERT_TRUE(decode_body(done[0], d));
  EXPECT_EQ(d.cmd_seq, tx_seq);
  EXPECT_EQ(d.strobe_sent, 64U);
}

// === What the queue dropped and what it counted ===

TEST_F(WhiteBox, EveryFrameOfAFloodIsDeliveredOrCountedAsDroppedAndTheStatsAgree) {
  rx_on(CH20);
  settle(1);
  device.link(0).set_capacity(0);
  device.link(0).set_hold(true);
  const uint8_t stats_seq = send(MsgType::GET_STATS, codec::GetStats{0});
  constexpr int FRAMES = 100;
  const uint64_t base = device.clock().now_us() + 1000;
  for (int i = 0; i < FRAMES; i++)
    device.air().add_frame(
        SimAir::peer_frame(CH20, base + static_cast<uint64_t>(i) * 1000, {1, 2, static_cast<uint8_t>(i)}));
  device.clock().advance(FRAMES * 1000 + 10000);
  device.link(0).set_hold(false);
  device.poll();
  settle(10000);
  const size_t delivered = of(MsgType::RX_FRAME).size();
  const uint32_t dropped = overflow_dropped();
  EXPECT_GT(dropped, 0U);
  EXPECT_EQ(delivered + dropped, static_cast<size_t>(FRAMES));
  send(MsgType::GET_STATS, codec::GetStats{0});
  settle(10);
  const auto stats = of(MsgType::STATS);
  ASSERT_EQ(stats.size(), 2U);
  EXPECT_EQ(stats[0].body[0], stats_seq);
  EXPECT_EQ(stats_counter(1, 3), dropped);                        // rx_overflow counts what was dropped...
  EXPECT_EQ(stats_counter(1, 0), static_cast<uint32_t>(FRAMES));  // ...and rx_ok every good frame the radio received
}

TEST_F(WhiteBox, ADrainedTrainOf511FramesAMillisecondApartIsDeliveredFrameForFrame) {
  enable(::bridle::event_mask::LOG);
  rx_on(CH20);
  settle(1);
  constexpr int FRAMES = 511;
  const uint64_t base = device.clock().now_us() + 1000;
  for (int i = 0; i < FRAMES; i++)
    device.air().add_frame(SimAir::peer_frame(CH20, base + static_cast<uint64_t>(i) * 1000,
                                              {0, 0, 0, static_cast<uint8_t>(i), static_cast<uint8_t>(i >> 8)}));
  for (int ms = 0; ms < FRAMES + 20; ms++)
    settle(1000);
  send(MsgType::GET_STATS, codec::GetStats{0});
  settle(10);
  EXPECT_EQ(stats_counter(0, 0), static_cast<uint32_t>(FRAMES)) << "rx_ok";
  // A host that drains the link loses nothing: every frame is an `rx_frame`, none an overflow.
  EXPECT_EQ(of(MsgType::RX_FRAME).size(), static_cast<size_t>(FRAMES));
  EXPECT_EQ(overflow_dropped(), 0U);
}

TEST_F(WhiteBox, EveryLogIsDeliveredOrCountedAsDroppedWhileTheHostDoesNotRead) {
  enable(::bridle::event_mask::LOG);
  device.link(0).set_capacity(0);
  device.link(0).set_hold(true);
  // Each of these `tx` commands answers with one error. The channel is busy (a peer carrier that outlasts
  // the test), and a command that reaches its clear-channel check answers error(channel_busy) and logs
  // a warning. The commands that waited behind the full queue are taken in together after the release,
  // so those that find the radio still waiting for its check are answered error(radio_busy), with no log.
  carrier(CH20, 500000);
  std::vector<uint8_t> sent;
  for (int i = 0; i < 40; i++) {
    codec::Tx tx;
    tx.freq_hz = CH20;
    tx.flags = ::bridle::tx_flags::CCA;
    tx.cca_threshold_dbm = -75;
    const uint8_t payload[] = {1};
    tx.payload = payload;
    tx.payload_len = 1;
    sent.push_back(send(MsgType::TX, tx));
    device.clock().advance(100);
  }
  device.link(0).set_hold(false);
  device.poll();
  settle(20000);  // the commands that waited behind the full queue are taken in and answered
  settle(20000);
  size_t channel_busy = 0;
  for (const Wire &w : of(MsgType::ERROR)) {
    codec::Error e;
    ASSERT_TRUE(decode_body(w, e));
    if (e.code == static_cast<uint8_t>(ErrorCode::CHANNEL_BUSY))
      channel_busy++;
  }
  const size_t logs = of(MsgType::LOG).size();
  send(MsgType::GET_STATS, codec::GetStats{0});
  settle(10);
  ASSERT_EQ(of(MsgType::STATS).size(), 1U);
  const uint32_t log_dropped = stats_counter(0, 8);
  // A reply is never dropped: every command got its one error. A log may be: each channel_busy
  // logged once, and what was delivered and what was counted add up to those.
  EXPECT_EQ(of(MsgType::ERROR).size(), sent.size());
  EXPECT_GT(channel_busy, 0U);
  EXPECT_EQ(logs + log_dropped, channel_busy);  // whether or not the queue had to drop any
}

TEST_F(WhiteBoxGfsk, AnRxScanBehindAFrameWaitsAndDoesNotCutTheFrameAndGetRssiIsRadioBusyMeanwhile) {
  configure_gfsk(250000, ::bridle::event_mask::RX_ABORT | ::bridle::event_mask::RX_START);
  send(MsgType::RX_ON, codec::RxOn{GFSK, F868_CH2, 0});
  settle(1000);
  frame_at(F868_CH2, device.clock().now_us() + 1000, 1024);  // about 213 ms of preamble, then the frame
  settle(20000);
  ASSERT_EQ(device.core()->state(GFSK), kite::core::RadioState::RECEIVING);
  scan_868(2700);  // acked at once, applied after the frame
  EXPECT_EQ(device.core()->state(GFSK), kite::core::RadioState::RECEIVING) << "the frame is not cut";
  // A refused command changes nothing: the scan still waits.
  codec::RxScan refused;
  refused.radio = GFSK;
  refused.dwell_us = 100;
  refused.num_freqs = 1;
  std::vector<uint8_t> one = le32(F868_CH1);
  refused.freqs = one.data();
  send(MsgType::RX_SCAN, refused);
  EXPECT_EQ(device.core()->state(GFSK), kite::core::RadioState::RECEIVING);
  const uint8_t busy_seq = send(MsgType::GET_RSSI, codec::RadioOnly{GFSK});
  take();
  bool busy_seen = false;
  for (const Wire &w : of(MsgType::ERROR)) {
    codec::Error e;
    ASSERT_TRUE(decode_body(w, e));
    busy_seen = busy_seen || (e.cmd_seq == busy_seq && e.code == static_cast<uint8_t>(ErrorCode::RADIO_BUSY));
  }
  EXPECT_TRUE(busy_seen) << "get_rssi behind a waiting rx_scan is busy at once";
  EXPECT_TRUE(of(MsgType::RSSI).empty());
  device.clock().advance(400000);
  take();
  ASSERT_EQ(of(MsgType::RX_FRAME).size(), 1U) << "the frame arrived whole";
  EXPECT_TRUE(of(MsgType::RX_ABORT).empty());
  EXPECT_EQ(device.core()->state(GFSK), kite::core::RadioState::SCAN) << "and the scan started after it";
  send(MsgType::GET_RSSI, codec::RadioOnly{GFSK});
  settle(1000);
  EXPECT_EQ(of(MsgType::RSSI).size(), 1U) << "once the frame is over a reading follows";
}

TEST_F(WhiteBoxGfsk, ADrainedTrainOfGfskFramesIsDeliveredFrameForFrame) {
  configure_gfsk(0, ::bridle::event_mask::LOG);
  send(MsgType::RX_ON, codec::RxOn{GFSK, F868_CH2, 0});
  settle(1000);
  constexpr int FRAMES = 300;
  const uint64_t base = device.clock().now_us() + 1000;
  for (int i = 0; i < FRAMES; i++)
    frame_at(F868_CH2, base + static_cast<uint64_t>(i) * 16000, 4);  // back to back but for a 3 ms gap
  for (int ms = 0; ms < FRAMES * 16 + 50; ms++)
    settle(1000);
  send(MsgType::GET_STATS, codec::GetStats{0});
  settle(10);
  EXPECT_EQ(stats_counter(0, 0), static_cast<uint32_t>(FRAMES)) << "rx_ok";
  EXPECT_EQ(of(MsgType::RX_FRAME).size(), static_cast<size_t>(FRAMES)) << "a host that drains the link loses nothing";
  EXPECT_EQ(overflow_dropped(), 0U);
}

TEST_F(WhiteBoxGfsk, AGetRssiRightAfterARetuneWaitsForTheReceiverStartUpAndSettle) {
  configure_gfsk(250000, 0);
  send(MsgType::RX_ON, codec::RxOn{GFSK, F868_CH2, 0});
  settle(10000);
  send(MsgType::RX_ON, codec::RxOn{GFSK, F868_CH3, 0});
  send(MsgType::GET_RSSI, codec::RadioOnly{GFSK});
  take();
  EXPECT_TRUE(of(MsgType::RSSI).empty());
  settle(kite::models::sx1262::RX_ON_LATENCY_US + kite::models::sx1262::RSSI_SETTLE_US - 1);
  EXPECT_TRUE(of(MsgType::RSSI).empty());
  settle(1);
  EXPECT_EQ(of(MsgType::RSSI).size(), 1U);
}

}  // namespace
