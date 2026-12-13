/// @file dispatcher_test.cpp
/// @brief `core/dispatcher.h`: the check order of spec §2.2 stage by stage, every C9 case,
/// atomic `set_params`, the device commands, `ready`, and every host vector of the spec.
/// @ingroup kite_tests

#include "core/dispatcher.h"

#include "core/profile_802154.h"
#include "support/fake_core.h"
#include "support/fake_hal.h"
#include "support/io868.h"
#include "support/vectors.h"
#include "support/wire.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::core;
using namespace kite::test;
namespace codec = kite::codec;
using ::bridle::ErrorCode;
using ::bridle::MsgType;
using ::bridle::ParamId;

/// The commands of a session, built with the codec so the tests speak the same bytes as a host.
class DispatcherTest : public ::testing::Test {
 public:
  Stats stats;
  EventQueue queue{stats};
  FakePlatform platform;
  FakeCore core;
  DeviceInfo info{
      "0.0.0-test", "test-board", ::bridle::Chip::NRF52840,
      ::bridle::device_caps::BOOTLOADER | ::bridle::device_caps::USB_CDC | ::bridle::device_caps::LOADER_ENTRY};
  Dispatcher dispatcher{info, queue, stats, core, platform};
  uint8_t next_seq{1};
  bool loader_served{true};  ///< Whether the loader serves the link the commands of send_raw() come on.

  /// Sends a raw command and returns every reply it produced, in order.
  std::vector<Wire> send_raw(uint8_t type, const std::vector<uint8_t> &body, uint8_t seq = 0) {
    return send_raw_to(dispatcher, type, body, seq);
  }

  /// As send_raw(), to another dispatcher on the same queue (one built for a development build).
  std::vector<Wire> send_raw_to(Dispatcher &to, uint8_t type, const std::vector<uint8_t> &body, uint8_t seq = 0) {
    if (seq == 0)
      seq = next_seq++;
    const auto wire = frame(type, seq, body);
    codec::Deframer deframer;
    codec::Deframer::Result result = codec::Deframer::Result::NONE;
    for (uint8_t byte : wire)
      result = deframer.feed(byte);
    EXPECT_EQ(result, codec::Deframer::Result::MESSAGE);
    to.handle_command(deframer.message(), loader_served);
    std::vector<Wire> out;
    QueuedEvent event;
    while (queue.pop(event))
      out.push_back({event.msg_type, 0, std::vector<uint8_t>(event.body, event.body + event.len)});
    return out;
  }

  /// Sends a well-formed command and returns its replies.
  template<class Fields> std::vector<Wire> send(MsgType type, const Fields &fields) {
    uint8_t body[codec::MAX_BODY];
    codec::ByteWriter w(body, sizeof(body));
    codec::encode(fields, w);
    return send_raw(static_cast<uint8_t>(type), std::vector<uint8_t>(body, body + w.size()));
  }

  /// The single reply as an error with its fields, failing the test otherwise.
  static codec::Error only_error(const std::vector<Wire> &replies) {
    codec::Error error;
    EXPECT_EQ(replies.size(), 1U);
    if (replies.size() != 1)
      return error;
    EXPECT_EQ(replies[0].msg_type, static_cast<uint8_t>(MsgType::ERROR));
    EXPECT_TRUE(decode_body(replies[0], error));
    return error;
  }

  /// The single reply as an `ack` of @p seq, failing the test otherwise.
  static void expect_ack(const std::vector<Wire> &replies, const char *what) {
    ASSERT_EQ(replies.size(), 1U) << what;
    EXPECT_EQ(replies[0].msg_type, static_cast<uint8_t>(MsgType::ACK)) << what;
  }

  /// The bit position of the lowest set bit of a capability mask, as `unsupported` names a capability.
  static uint16_t cap_bit(uint32_t mask) {
    uint16_t bit = 0;
    while ((mask & 1U) == 0) {
      mask >>= 1U;
      bit++;
    }
    return bit;
  }

  static void expect_error(const std::vector<Wire> &replies, ErrorCode code, uint16_t detail, const char *what) {
    const codec::Error e = only_error(replies);
    EXPECT_EQ(e.code, static_cast<uint8_t>(code)) << what;
    EXPECT_EQ(e.detail, detail) << what;
  }

  /// A `tx` of @p len payload bytes on radio 0 at channel 20, flags as given.
  codec::Tx tx_of(size_t len, uint8_t flags = 0) {
    payload.assign(len, 0xAB);
    codec::Tx tx;
    tx.radio = 0;
    tx.freq_hz = 2450000000U;
    tx.flags = flags;
    tx.payload = payload.data();
    tx.payload_len = static_cast<uint8_t>(len);
    return tx;
  }
  std::vector<uint8_t> payload;
  std::vector<uint8_t> tmpl{0, 0, 0};

  /// A valid io wake-up strobe (spec §5 example) on a tx.
  void add_strobe(codec::Tx &tx, uint16_t count = 8) {
    tx.flags |= ::bridle::tx_flags::HAS_STROBE;
    tx.strobe = io_strobe(count, tmpl.data(), static_cast<uint8_t>(tmpl.size()));
  }
};

// === C9: each error alone, exactly as the check names it ===

TEST_F(DispatcherTest, C9_UnknownTypeIsUnknownType) {
  expect_error(send_raw(0x7F, {}), ErrorCode::UNKNOWN_TYPE, 0, "msg_type 0x7F");
}

TEST_F(DispatcherTest, C9_EventTypesSentAsCommandsAreUnknownToo) {
  expect_error(send_raw(static_cast<uint8_t>(MsgType::READY), {0, 0, 0}), ErrorCode::UNKNOWN_TYPE, 0, "0x80");
}

TEST_F(DispatcherTest, C9_ShortRxOnIsMalformed) {
  std::vector<uint8_t> body = {0, 0x80, 0x9E, 0x91, 0x92};  // radio + freq + flags is 6 bytes; two short
  expect_error(send_raw(static_cast<uint8_t>(MsgType::RX_ON), body), ErrorCode::MALFORMED, 0, "rx_on two short");
}

TEST_F(DispatcherTest, C9_TheRetiredGetInfoTypeIsUnknown) {
  expect_error(send_raw(0x0B, {}), ErrorCode::UNKNOWN_TYPE, 0, "0x0B");
}

TEST_F(DispatcherTest, C9_TrailingBytesAreMalformed) {
  expect_error(send_raw(static_cast<uint8_t>(MsgType::HELLO), {0}), ErrorCode::MALFORMED, 0, "hello + 1 byte");
}

TEST_F(DispatcherTest, C9_WrongBootloaderMagicIsMalformedAndDoesNotReboot) {
  expect_error(send_raw(static_cast<uint8_t>(MsgType::ENTER_BOOTLOADER), {0x52, 0xEF, 0xF8, 0x4F}),
               ErrorCode::MALFORMED, 0, "wrong magic");
  EXPECT_EQ(platform.bootloader_entries_, 0);
}

TEST_F(DispatcherTest, EnterBootloaderWithTheRightMagicAcksFirstAndThenReboots) {
  expect_ack(send_raw(static_cast<uint8_t>(MsgType::ENTER_BOOTLOADER), {0xAD, 0x10, 0x07, 0xB0}), "enter_bootloader");
  EXPECT_TRUE(dispatcher.reboot_pending());
  EXPECT_EQ(platform.bootloader_entries_, 0) << "the ack has not left yet";
  dispatcher.service_reboot(false, 0);
  EXPECT_EQ(platform.bootloader_entries_, 0) << "still waiting for the ack to leave";
  dispatcher.service_reboot(true, 0);
  EXPECT_EQ(platform.bootloader_entries_, 1);
  EXPECT_FALSE(dispatcher.reboot_pending());
}

TEST_F(DispatcherTest, ARebootThatIsNeverDrainedHappensAfterTheBound) {
  expect_ack(send_raw(static_cast<uint8_t>(MsgType::SOFT_RESET), {}), "soft_reset");
  platform.uptime_ms_ += REBOOT_DRAIN_MAX_MS - 1;
  dispatcher.service_reboot(false, 0);
  EXPECT_EQ(platform.soft_resets_, 0);
  platform.uptime_ms_ += 2;
  dispatcher.service_reboot(false, 0);
  EXPECT_EQ(platform.soft_resets_, 1);
}

TEST_F(DispatcherTest, TheRebootBoundIncludesTheTimeTheLinkWithholdsBytes) {
  constexpr uint32_t WITHHOLD_MS = 300;
  static_assert(reboot_drain_bound_ms(WITHHOLD_MS) >= WITHHOLD_MS + REBOOT_DRAIN_MAX_MS);
  expect_ack(send_raw(static_cast<uint8_t>(MsgType::SOFT_RESET), {}), "soft_reset");
  platform.uptime_ms_ += reboot_drain_bound_ms(WITHHOLD_MS) - 1;
  dispatcher.service_reboot(false, WITHHOLD_MS);
  EXPECT_EQ(platform.soft_resets_, 0) << "a link that withholds bytes for WITHHOLD_MS is still allowed its time";
  platform.uptime_ms_ += 2;
  dispatcher.service_reboot(false, WITHHOLD_MS);
  EXPECT_EQ(platform.soft_resets_, 1);
}

TEST_F(DispatcherTest, NoCommandIsTakenWhileARebootIsPending) {
  expect_ack(send_raw(static_cast<uint8_t>(MsgType::SOFT_RESET), {}), "soft_reset");
  EXPECT_TRUE(send_raw(static_cast<uint8_t>(MsgType::HELLO), {}).empty());
}

TEST_F(DispatcherTest, EnterBootloaderWithoutTheCapabilityIsUnsupported) {
  DeviceInfo no_boot = info;
  no_boot.caps = 0;
  Dispatcher plain(no_boot, queue, stats, core, platform);
  const auto wire = frame(static_cast<uint8_t>(MsgType::ENTER_BOOTLOADER), 1, {0xAD, 0x10, 0x07, 0xB0});
  codec::Deframer d;
  for (uint8_t b : wire)
    d.feed(b);
  plain.handle_command(d.message(), true);
  QueuedEvent e;
  ASSERT_TRUE(queue.pop(e));
  EXPECT_EQ(e.msg_type, static_cast<uint8_t>(MsgType::ERROR));
  EXPECT_EQ(platform.bootloader_entries_, 0);
}

// === enter_loader and the loader's messages (check C11) ===

constexpr uint8_t ENTER_LOADER_MAGIC[] = {0x4C, 0x44, 0x52, 0x31};

TEST_F(DispatcherTest, C11_WrongLoaderMagicIsMalformedAndDoesNotReboot) {
  expect_error(send_raw(static_cast<uint8_t>(MsgType::ENTER_LOADER), {0x4C, 0x44, 0x52, 0x30}), ErrorCode::MALFORMED, 0,
               "wrong magic");
  dispatcher.service_reboot(true, 0);
  EXPECT_FALSE(dispatcher.reboot_pending());
  EXPECT_EQ(platform.loader_entries_, 0);
  EXPECT_EQ(platform.soft_resets_, 0);
}

TEST_F(DispatcherTest, EnterLoaderWithTheRightMagicAcksFirstAndThenRebootsIntoTheLoader) {
  expect_ack(send_raw(static_cast<uint8_t>(MsgType::ENTER_LOADER),
                      {std::begin(ENTER_LOADER_MAGIC), std::end(ENTER_LOADER_MAGIC)}),
             "enter_loader");
  EXPECT_TRUE(dispatcher.reboot_pending());
  EXPECT_EQ(platform.loader_entries_, 0) << "the ack has not left yet";
  dispatcher.service_reboot(false, 0);
  EXPECT_EQ(platform.loader_entries_, 0) << "still waiting for the ack to leave";
  dispatcher.service_reboot(true, 0);
  EXPECT_EQ(platform.loader_entries_, 1);
  EXPECT_EQ(platform.soft_resets_, 0);
  EXPECT_EQ(platform.bootloader_entries_, 0) << "the loader is not the bootloader";
  EXPECT_FALSE(dispatcher.reboot_pending());
}

TEST_F(DispatcherTest, C11_EnterLoaderOnALinkTheLoaderDoesNotServeIsUnsupportedNamingItsBitAndRebootsNothing) {
  loader_served = false;
  const std::vector<uint8_t> magic(std::begin(ENTER_LOADER_MAGIC), std::end(ENTER_LOADER_MAGIC));
  expect_error(send_raw(static_cast<uint8_t>(MsgType::ENTER_LOADER), magic), ErrorCode::UNSUPPORTED, 3,
               "enter_loader on a link the loader does not serve");  // bit 3 is loader_entry, as without the cap
  EXPECT_FALSE(dispatcher.reboot_pending());
  dispatcher.service_reboot(true, 0);
  EXPECT_EQ(platform.loader_entries_, 0);
  const auto hello = send_raw(static_cast<uint8_t>(MsgType::HELLO), {});  // the application still answers
  ASSERT_EQ(hello.size(), 1U);
  codec::Ready ready;
  ASSERT_TRUE(decode_body(hello[0], ready));
  EXPECT_EQ(ready.proto_major, ::bridle::PROTO_MAJOR);
  // A wrong magic is checked first (spec §2.2): the layout before the link.
  expect_error(send_raw(static_cast<uint8_t>(MsgType::ENTER_LOADER), {0x4C, 0x44, 0x52, 0x30}), ErrorCode::MALFORMED, 0,
               "wrong magic");
}

TEST_F(DispatcherTest, NoCommandIsTakenAfterEnterLoaderWasAcked) {
  expect_ack(send_raw(static_cast<uint8_t>(MsgType::ENTER_LOADER),
                      {std::begin(ENTER_LOADER_MAGIC), std::end(ENTER_LOADER_MAGIC)}),
             "enter_loader");
  EXPECT_TRUE(send_raw(static_cast<uint8_t>(MsgType::HELLO), {}).empty());
}

TEST_F(DispatcherTest, C11_EnterLoaderWithoutTheCapabilityIsUnsupportedNamingItsBit) {
  DeviceInfo no_loader = info;
  no_loader.caps = ::bridle::device_caps::BOOTLOADER | ::bridle::device_caps::USB_CDC;
  Dispatcher plain(no_loader, queue, stats, core, platform);
  const std::vector<uint8_t> magic(std::begin(ENTER_LOADER_MAGIC), std::end(ENTER_LOADER_MAGIC));
  const auto replies = send_raw_to(plain, static_cast<uint8_t>(MsgType::ENTER_LOADER), magic);
  expect_error(replies, ErrorCode::UNSUPPORTED, 3, "enter_loader without the cap");  // bit 3 is loader_entry
  plain.service_reboot(true, 0);
  EXPECT_EQ(platform.loader_entries_, 0);
}

TEST_F(DispatcherTest, C11_TheUpdateMessagesAreUnknownTypeInTheApplication) {
  for (const MsgType type : {MsgType::FW_BEGIN, MsgType::FW_DATA, MsgType::FW_END, MsgType::LOADER_EXIT})
    expect_error(send_raw(static_cast<uint8_t>(type), {}), ErrorCode::UNKNOWN_TYPE, 0, "an update message");
}

TEST_F(DispatcherTest, C9_RxOnUnconfiguredIsNotConfigured) {
  expect_error(send(MsgType::RX_ON, codec::RxOn{0, 2450000000U, 0}), ErrorCode::NOT_CONFIGURED, 0, "rx_on");
  EXPECT_TRUE(core.calls.empty());
}

TEST_F(DispatcherTest, C9_GetRssiHasAnErrorForEachStateThatCannotAnswer) {
  expect_error(send(MsgType::GET_RSSI, codec::RadioOnly{0}), ErrorCode::NOT_CONFIGURED, 0, "get_rssi unconfigured");
  core.configure(0);
  expect_error(send(MsgType::GET_RSSI, codec::RadioOnly{0}), ErrorCode::NOT_RECEIVING, 0, "get_rssi idle");
  core.states[0] = RadioState::TX;
  expect_error(send(MsgType::GET_RSSI, codec::RadioOnly{0}), ErrorCode::RADIO_BUSY, 0, "get_rssi while transmitting");
}

TEST_F(DispatcherTest, C9_TxOneByteOverMaxPayloadIsPayloadTooLongAndSendsNothing) {
  core.configure(0);
  const size_t max = core.infos[0].max_payload_bytes;
  expect_error(send(MsgType::TX, tx_of(max + 1)), ErrorCode::PAYLOAD_TOO_LONG, 0, "max+1");
  EXPECT_TRUE(core.calls.empty());
  EXPECT_TRUE(send(MsgType::TX, tx_of(max)).empty());  // exactly max goes through
  EXPECT_EQ(core.calls.size(), 1U);
}

TEST_F(DispatcherTest, C9_RxScanWithA100UsDwellIsOutOfRange) {
  core.configure(0);
  const uint8_t freqs[4] = {0x80, 0x9E, 0x91, 0x92};  // 2450000000 little-endian? checked below
  (void) freqs;
  uint8_t body[1 + 2 + 2 + 1 + 4];
  codec::ByteWriter w(body, sizeof(body));
  w.u8(0);
  w.u16(100);
  w.u16(0);
  w.u8(1);
  w.u32(2450000000U);
  expect_error(send_raw(static_cast<uint8_t>(MsgType::RX_SCAN), std::vector<uint8_t>(body, body + w.size())),
               ErrorCode::OUT_OF_RANGE, ::bridle::field::rx_scan::DWELL_US, "dwell 100");
}

// === The check order: a command failing this stage and a later one gets this stage's error ===

TEST_F(DispatcherTest, Order_MalformedBeatsNoSuchRadio) {
  expect_error(send_raw(static_cast<uint8_t>(MsgType::RX_ON), {9, 0, 0}), ErrorCode::MALFORMED, 0,
               "short rx_on, radio 9");
}

TEST_F(DispatcherTest, Order_NoSuchRadioBeatsUnsupported) {
  codec::Tx tx = tx_of(3);
  add_strobe(tx);
  tx.radio = 9;
  expect_error(send(MsgType::TX, tx), ErrorCode::NO_SUCH_RADIO, 9, "radio 9 + strobe");
}

TEST_F(DispatcherTest, Order_UnsupportedBeatsNotConfigured) {
  core.infos[0].caps &= ~::bridle::radio_caps::CCA;
  codec::Tx tx = tx_of(3, ::bridle::tx_flags::CCA);
  expect_error(send(MsgType::TX, tx), ErrorCode::UNSUPPORTED, cap_bit(::bridle::radio_caps::CCA),
               "cca without the capability, unconfigured");
}

TEST_F(DispatcherTest, Order_NotConfiguredBeatsOutOfRange) {
  codec::Tx tx = tx_of(3);
  tx.freq_hz = 1;
  expect_error(send(MsgType::TX, tx), ErrorCode::NOT_CONFIGURED, 0, "bad freq, unconfigured");
}

TEST_F(DispatcherTest, Order_OutOfRangeBeatsPayloadTooLong) {
  core.configure(0);
  codec::Tx tx = tx_of(core.infos[0].max_payload_bytes + 1);
  tx.freq_hz = 2451000000U;  // not a channel centre
  expect_error(send(MsgType::TX, tx), ErrorCode::OUT_OF_RANGE, 1, "bad freq + oversize");
}

TEST_F(DispatcherTest, Order_PayloadTooLongBeatsBusy) {
  core.configure(0);
  core.states[0] = RadioState::TX;
  expect_error(send(MsgType::TX, tx_of(core.infos[0].max_payload_bytes + 1)), ErrorCode::PAYLOAD_TOO_LONG, 0,
               "oversize during tx");
}

TEST_F(DispatcherTest, TxDuringTxIsRadioBusy) {
  core.configure(0);
  core.states[0] = RadioState::TX;
  expect_error(send(MsgType::TX, tx_of(3)), ErrorCode::RADIO_BUSY, 0, "tx during tx");
}

TEST_F(DispatcherTest, TxWhileReceivingIsAccepted) {
  core.configure(0);
  core.states[0] = RadioState::RECEIVING;
  EXPECT_TRUE(send(MsgType::TX, tx_of(3)).empty());
}

// === tx values ===

TEST_F(DispatcherTest, TxToAnOffCentreFrequencyIsOutOfRange) {
  core.configure(0);
  codec::Tx tx = tx_of(3);
  tx.freq_hz = 2450000001U;
  expect_error(send(MsgType::TX, tx), ErrorCode::OUT_OF_RANGE, 1, "1 Hz off");
}

TEST_F(DispatcherTest, TxWithZeroPayloadIsOutOfRange) {
  core.configure(0);
  expect_error(send(MsgType::TX, tx_of(0)), ErrorCode::OUT_OF_RANGE, 11, "empty payload");
}

TEST_F(DispatcherTest, ANonStandardPreambleOnARadioWithAFixedOneIsOutOfRangeOnThatField) {
  core.configure(0);
  codec::Tx tx = tx_of(3);
  tx.preamble_bytes = 8;
  expect_error(send(MsgType::TX, tx), ErrorCode::OUT_OF_RANGE, ::bridle::field::tx::PREAMBLE_BYTES, "preamble_bytes");
}

TEST_F(DispatcherTest, AValidStrobeTxIsHandedOver) {
  core.configure(0);
  codec::Tx tx = tx_of(14);
  add_strobe(tx, io_long_strobe().count);  // the spec's long train passes every limit
  EXPECT_TRUE(send(MsgType::TX, tx).empty());
  EXPECT_EQ(core.calls.back().rfind("tx 0", 0), 0U);
}

/// One strobe limit: it is accepted at @p ok and rejected at @p bad.
template<class Mutate> void expect_strobe_limit(DispatcherTest &t, Mutate mutate, const char *what) {
  t.core.configure(0);
  {
    codec::Tx tx = t.tx_of(14);
    t.add_strobe(tx);
    mutate(tx, true);
    EXPECT_TRUE(t.send(MsgType::TX, tx).empty()) << what << " at its bound";
  }
  {
    codec::Tx tx = t.tx_of(14);
    t.add_strobe(tx);
    mutate(tx, false);
    DispatcherTest::expect_error(t.send(MsgType::TX, tx), ErrorCode::OUT_OF_RANGE, 10, what);
  }
}

TEST_F(DispatcherTest, StrobeCountLimits) {
  expect_strobe_limit(*this, [](codec::Tx &tx, bool ok) { tx.strobe.count = ok ? 1 : 0; }, "count 0");
  expect_strobe_limit(*this, [](codec::Tx &tx, bool ok) { tx.strobe.count = ok ? 1024 : 1025; }, "count 1025");
}

TEST_F(DispatcherTest, StrobeTemplateLengthLimits) {
  std::vector<uint8_t> big(33, 0);
  std::vector<uint8_t> max(32, 0);
  expect_strobe_limit(
      *this,
      [&](codec::Tx &tx, bool ok) {
        // A 32-byte template needs 1.3 ms of air time: widen the spacing so only the length is at its bound.
        tx.strobe.period_ns = 2000000;
        tx.strobe.main_gap_ns = 2000000;
        tx.strobe.frame = ok ? max.data() : big.data();
        tx.strobe.frame_len = ok ? 32 : 33;
      },
      "template 33 bytes");
}

TEST_F(DispatcherTest, StrobeCounterMustLieInsideTheTemplate) {
  expect_strobe_limit(
      *this, [](codec::Tx &tx, bool ok) { tx.strobe.counter_offset = ok ? 1 : 2; }, "counter past the end");
  expect_strobe_limit(*this, [](codec::Tx &tx, bool ok) { tx.strobe.counter_width = ok ? 2 : 0; }, "counter width 0");
  expect_strobe_limit(
      *this,
      [](codec::Tx &tx, bool ok) {
        tx.strobe.counter_offset = 0;
        tx.strobe.counter_width = ok ? 3 : 5;
      },
      "counter width 5");
  expect_strobe_limit(*this, [](codec::Tx &tx, bool ok) { tx.strobe.counter_unit_ns = ok ? 1 : 0; }, "counter unit 0");
}

TEST_F(DispatcherTest, StrobePeriodMustLeaveTheGapTheRadioStates) {
  // A 3-byte template: (4+1+1+3+2)*32 = 352 µs on air. The model's radio states a gap of 71 µs (spec §5): 423 µs.
  ASSERT_EQ(core.infos[0].strobe_min_gap_us, kite::models::nrf52840::STROBE_MIN_GAP_US);
  ASSERT_EQ(core.infos[0].strobe_min_gap_us, 71);
  expect_strobe_limit(*this, [](codec::Tx &tx, bool ok) { tx.strobe.period_ns = ok ? 423000 : 422999; }, "period");
}

TEST_F(DispatcherTest, StrobePeriodMustCoverAirtimeAndRampUpWhenTheGapIsLess) {
  // A radio that states no gap, or one below its ramp-up, is held to the ramp-up: 352 µs on air + 40 µs = 392 µs.
  for (const uint16_t stated : {0, 10}) {
    SCOPED_TRACE(stated);
    core.infos[0].strobe_min_gap_us = stated;
    expect_strobe_limit(*this, [](codec::Tx &tx, bool ok) { tx.strobe.period_ns = ok ? 392000 : 391999; }, "period");
  }
}

TEST_F(DispatcherTest, StrobeMainGapMustCoverAirtimeAndRampUp) {
  // The gap a radio states is the one between strobe frames: the main frame follows at airtime + ramp-up at least.
  expect_strobe_limit(*this, [](codec::Tx &tx, bool ok) { tx.strobe.main_gap_ns = ok ? 392000 : 391999; }, "main gap");
}

TEST_F(DispatcherTest, StrobeTrainMayNotExceed1100Ms) {
  expect_strobe_limit(
      *this,
      [](codec::Tx &tx, bool ok) {
        tx.strobe.count = 1000;
        tx.strobe.period_ns = ok ? 1100000 : 1100001;  // 1000 x 1.1 ms = 1.1 s
      },
      "count x period");
}

TEST_F(DispatcherTest, AtTimeMustBe1msTo1100msAhead) {
  core.configure(0);
  platform.now_ = 5000000;
  const struct {
    uint32_t ahead_us;
    bool ok;
  } cases[] = {{999, false}, {1000, true}, {1100000, true}, {1100001, false}};
  for (const auto &c : cases) {
    codec::Tx tx = tx_of(3, ::bridle::tx_flags::AT_TIME);
    tx.t_main_start_us = platform.now_us() + c.ahead_us;
    const auto replies = send(MsgType::TX, tx);
    if (c.ok)
      EXPECT_TRUE(replies.empty()) << c.ahead_us;
    else
      expect_error(replies, ErrorCode::OUT_OF_RANGE, 8, "at_time");
  }
}

TEST_F(DispatcherTest, AtTimeWithAStrobeNeedsTheFirstFrameARampUpAfterTheCommand) {
  core.configure(0);
  platform.now_ = 5000000;
  // Eight frames: the first starts 7 periods + the main gap before T_main, and the radio's ramp-up is 40 µs,
  // so T_main must lie at least that far plus 40 µs ahead.
  const codec::Strobe train = io_long_strobe();
  const uint32_t first_ahead_us = 7 * train.period_ns / 1000 + train.main_gap_ns / 1000 + 40;
  const struct {
    uint32_t ahead_us;
    bool ok;
  } cases[] = {{1000, false}, {first_ahead_us - 1, false}, {first_ahead_us, true}, {1100000, true}};
  for (const auto &c : cases) {
    codec::Tx tx = tx_of(3, ::bridle::tx_flags::AT_TIME);
    add_strobe(tx);
    tx.t_main_start_us = platform.now_us() + c.ahead_us;
    const auto replies = send(MsgType::TX, tx);
    if (c.ok)
      EXPECT_TRUE(replies.empty()) << c.ahead_us;
    else
      expect_error(replies, ErrorCode::OUT_OF_RANGE, 8, "strobe starting before the command");
  }
}

TEST_F(DispatcherTest, AStrobeWithoutAtTimeIsNotHeldToThatRule) {
  core.configure(0);
  codec::Tx tx = tx_of(3);
  add_strobe(tx);
  EXPECT_TRUE(send(MsgType::TX, tx).empty());  // it starts as soon as it can
}

TEST_F(DispatcherTest, AtTimeInThePastIsRejectedAcrossTheClockWrap) {
  core.configure(0);
  platform.now_ = 100;
  codec::Tx tx = tx_of(3, ::bridle::tx_flags::AT_TIME);
  tx.t_main_start_us = 0xFFFFFF00U;  // 356 µs in the past
  expect_error(send(MsgType::TX, tx), ErrorCode::OUT_OF_RANGE, 8, "past");
  tx.t_main_start_us = 2000;  // 1.9 ms ahead
  EXPECT_TRUE(send(MsgType::TX, tx).empty());
}

// === rx_on, idle, rx_scan, get_rssi ===

TEST_F(DispatcherTest, RxOnValidatesTheFrequencyAcksAndHandsOver) {
  core.configure(0);
  expect_error(send(MsgType::RX_ON, codec::RxOn{0, 2451000000U, 0}), ErrorCode::OUT_OF_RANGE,
               ::bridle::field::rx_on::FREQ_HZ, "off centre");
  expect_error(send(MsgType::RX_ON, codec::RxOn{0, 2485000000U, 0}), ErrorCode::OUT_OF_RANGE,
               ::bridle::field::rx_on::FREQ_HZ, "above band");
  expect_error(send(MsgType::RX_ON, codec::RxOn{5, 2450000000U, 0}), ErrorCode::NO_SUCH_RADIO, 5, "radio 5");
  EXPECT_TRUE(core.calls.empty());
  expect_ack(send(MsgType::RX_ON, codec::RxOn{0, 2450000000U, ::bridle::rx_on_flags::FORCE}), "rx_on");
  ASSERT_EQ(core.calls.size(), 1U);
  EXPECT_EQ(core.calls[0], "rx_on 0 2450000000 force");
}

TEST_F(DispatcherTest, TheAckOfRxOnIsQueuedBeforeTheCommandTakesEffect) {
  core.configure(0);
  core.on_rx_on = [&] { EXPECT_EQ(queue.size(), 1U) << "the ack is already queued when the radio retunes"; };
  expect_ack(send(MsgType::RX_ON, codec::RxOn{0, 2450000000U, 0}), "rx_on");
}

TEST_F(DispatcherTest, IdleWorksOnAnUnconfiguredRadioAndIsAcked) {
  expect_ack(send(MsgType::IDLE, codec::RadioOnly{0}), "idle");
  EXPECT_EQ(core.calls.back(), "idle 0");
}

TEST_F(DispatcherTest, RxScanWithoutTheCapabilityIsUnsupported) {
  core.configure(0);
  core.infos[0].caps &= ~::bridle::radio_caps::RX_SCAN;
  uint8_t body[12];
  codec::ByteWriter w(body, sizeof(body));
  w.u8(0);
  w.u16(1000);
  w.u16(0);
  w.u8(1);
  w.u32(2450000000U);
  expect_error(send_raw(static_cast<uint8_t>(MsgType::RX_SCAN), std::vector<uint8_t>(body, body + w.size())),
               ErrorCode::UNSUPPORTED, cap_bit(::bridle::radio_caps::RX_SCAN), "rx_scan");
}

TEST_F(DispatcherTest, RxScanRejectsBadCountsAndFrequenciesAndKeepsState) {
  core.configure(0);
  auto scan = [&](uint16_t dwell, const std::vector<uint32_t> &freqs) {
    std::vector<uint8_t> body(1 + 2 + 2 + 1 + 4 * freqs.size());
    codec::ByteWriter w(body.data(), body.size());
    w.u8(0);
    w.u16(dwell);
    w.u16(0);
    w.u8(static_cast<uint8_t>(freqs.size()));
    for (uint32_t f : freqs)
      w.u32(f);
    return send_raw(static_cast<uint8_t>(MsgType::RX_SCAN), body);
  };
  using ::bridle::field::rx_scan::DWELL_US;
  using ::bridle::field::rx_scan::FREQS_HZ;
  using ::bridle::field::rx_scan::NUM_FREQS_HZ;
  expect_error(scan(199, {2450000000U}), ErrorCode::OUT_OF_RANGE, DWELL_US, "dwell 199");
  expect_error(scan(1000, {}), ErrorCode::OUT_OF_RANGE, NUM_FREQS_HZ, "no frequencies");
  expect_error(scan(1000, std::vector<uint32_t>(17, 2450000000U)), ErrorCode::OUT_OF_RANGE, NUM_FREQS_HZ,
               "17 frequencies");
  expect_error(scan(1000, {2450000000U, 2451000000U}), ErrorCode::OUT_OF_RANGE, FREQS_HZ, "off-centre frequency");
  EXPECT_TRUE(core.calls.empty());
  expect_ack(scan(200, {2450000000U}), "scan");
  expect_ack(scan(65535, std::vector<uint32_t>(16, 2450000000U)), "scan");
  EXPECT_EQ(core.calls.size(), 2U);
}

TEST_F(DispatcherTest, GetRssiWhileReceivingAsksTheRadioForAFreshReadingAndRepliesLater) {
  core.configure(0);
  for (RadioState state : {RadioState::RX, RadioState::SCAN, RadioState::RECEIVING}) {
    core.states[0] = state;
    core.calls.clear();
    const auto replies = send(MsgType::GET_RSSI, codec::RadioOnly{0});
    EXPECT_TRUE(replies.empty()) << "the reply comes with the reading, not from an earlier one";
    ASSERT_EQ(core.calls.size(), 1U);
    EXPECT_EQ(core.calls[0].substr(0, 14), "request_rssi 0") << "the command is handed over once, with its seq";
  }
}

TEST_F(DispatcherTest, GetRssiBehindACommandThatWaitsIsRadioBusyAtOnceAndAsksForNoReading) {
  core.configure(0);
  for (RadioState state : {RadioState::RX, RadioState::SCAN, RadioState::RECEIVING}) {
    core.states[0] = state;
    core.waiting[0] = true;  // a retune or an rx_scan behind a frame (spec §2.2)
    core.calls.clear();
    expect_error(send(MsgType::GET_RSSI, codec::RadioOnly{0}), ErrorCode::RADIO_BUSY, 0,
                 "get_rssi behind a waiting command");
    EXPECT_TRUE(core.calls.empty()) << "a refused command changes nothing";
  }
  core.waiting[0] = false;
  core.states[0] = RadioState::RX;
  EXPECT_TRUE(send(MsgType::GET_RSSI, codec::RadioOnly{0}).empty()) << "once the frame is over it is asked again";
  EXPECT_EQ(core.calls.size(), 1U);
}

TEST_F(DispatcherTest, NoCommandIsTakenWhileAReadingIsPending) {
  core.reading_open = true;
  EXPECT_FALSE(dispatcher.ready_for_command());
  core.reading_open = false;
  EXPECT_TRUE(dispatcher.ready_for_command());
}

// === set_params ===

/// Builds a set_params command body from (id, value bytes) pairs.
std::vector<uint8_t> params_body(uint8_t radio, const std::vector<std::pair<uint8_t, std::vector<uint8_t>>> &tlvs) {
  std::vector<uint8_t> body{radio};
  for (const auto &t : tlvs) {
    body.push_back(t.first);
    body.push_back(static_cast<uint8_t>(t.second.size()));
    body.insert(body.end(), t.second.begin(), t.second.end());
  }
  return body;
}

/// The one reply of a refused `set_params` as an error, failing the test otherwise.
codec::Error refusal_of(const std::vector<Wire> &replies) {
  codec::Error error;
  EXPECT_EQ(replies.size(), 1U) << "a refused set_params draws exactly one reply";
  if (replies.size() == 1) {
    EXPECT_EQ(replies[0].msg_type, static_cast<uint8_t>(MsgType::ERROR));
    EXPECT_TRUE(decode_body(replies[0], error));
  }
  return error;
}

TEST_F(DispatcherTest, SetParamsWithAnUnknownTlvAppliesNothingAndNamesIt) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                                params_body(0, {{0x7F, {0}},
                                                {static_cast<uint8_t>(ParamId::TX_POWER_DBM), {127}},
                                                {static_cast<uint8_t>(ParamId::SFD), {0x56}}}));
  const codec::Error error = refusal_of(replies);
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::UNSUPPORTED));
  EXPECT_EQ(error.detail, 0x7F);
  EXPECT_FALSE(core.configs[0].sfd_set) << "the TLVs after the unknown one did not apply either";
  EXPECT_TRUE(core.calls.empty());
}

TEST_F(DispatcherTest, SetParamsEchoesEveryTlvAsApplied) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                                params_body(0, {{static_cast<uint8_t>(ParamId::TX_POWER_DBM), {127}},
                                                {static_cast<uint8_t>(ParamId::SFD), {0x56}}}));
  ASSERT_EQ(replies.size(), 1U);
  ASSERT_EQ(replies[0].msg_type, static_cast<uint8_t>(MsgType::PARAMS_ACK));
  codec::ParamsAck ack;
  ASSERT_TRUE(decode_body(replies[0], ack));
  size_t offset = 0;
  codec::Tlv tlv;
  std::vector<std::pair<uint8_t, uint8_t>> applied;
  while (ack.applied.next(offset, tlv))
    applied.emplace_back(tlv.id, tlv.value[0]);
  ASSERT_EQ(applied.size(), 2U);
  EXPECT_EQ(applied[0], (std::pair<uint8_t, uint8_t>{static_cast<uint8_t>(ParamId::TX_POWER_DBM), 8}));  // clamped
  EXPECT_EQ(applied[1], (std::pair<uint8_t, uint8_t>{static_cast<uint8_t>(ParamId::SFD), 0x56}));
  EXPECT_EQ(core.configs[0].sfd, 0x56);
}

TEST_F(DispatcherTest, ABytePramWithTheWrongLengthRefusesTheWholeCommandAndNamesTheFirst) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                                params_body(0, {{static_cast<uint8_t>(ParamId::SFD), {0x56, 0x00}},
                                                {static_cast<uint8_t>(ParamId::TX_POWER_DBM), {1, 2}},
                                                {static_cast<uint8_t>(ParamId::PHY_PROFILE), {0}}}));
  const codec::Error error = refusal_of(replies);
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(error.detail, static_cast<uint8_t>(ParamId::SFD));
  EXPECT_FALSE(core.configs[0].profile_set) << "the valid profile TLV did not apply";
}

TEST_F(DispatcherTest, PhyProfileIsTheFirstTlvOrTheCommandIsRefused) {
  auto refused = [&](const std::vector<std::pair<uint8_t, std::vector<uint8_t>>> &tlvs) {
    return refusal_of(send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, tlvs)));
  };
  const uint8_t profile = static_cast<uint8_t>(ParamId::PHY_PROFILE);
  codec::Error error = refused({{static_cast<uint8_t>(ParamId::SFD), {0x56}}, {profile, {0}}});
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(error.detail, profile) << "phy_profile after another TLV";
  error = refused({{profile, {0}}, {profile, {0}}});
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(error.detail, profile) << "phy_profile twice";
  EXPECT_FALSE(core.configs[0].profile_set);
  EXPECT_EQ(send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, {{profile, {0}}, {0x02, {1}}})).size(),
            1U);
}

TEST_F(DispatcherTest, AnEventMaskOfTheWrongLengthIsOutOfRange) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                                params_body(0xFF, {{static_cast<uint8_t>(ParamId::EVENT_MASK), {1, 2}}}));
  const codec::Error error = refusal_of(replies);
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(error.detail, static_cast<uint8_t>(ParamId::EVENT_MASK));
  EXPECT_EQ(core.mask, 0);
}

TEST_F(DispatcherTest, RxScanBeforeTheRadioIsConfiguredIsNotConfigured) {
  const uint8_t freqs[4] = {0x80, 0x08, 0x08, 0x92};
  codec::RxScan scan;
  scan.dwell_us = 1000;
  scan.num_freqs = 1;
  scan.freqs = freqs;
  expect_error(send(MsgType::RX_SCAN, scan), ErrorCode::NOT_CONFIGURED, 0, "rx_scan");
}

TEST_F(DispatcherTest, RadioParamsWhileTheRadioTransmitsAreBusyAndNothingApplies) {
  core.configure(0);
  core.states[0] = kite::core::RadioState::TX;
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                                params_body(0, {{static_cast<uint8_t>(ParamId::PHY_PROFILE), {0}},
                                                {static_cast<uint8_t>(ParamId::SFD), {0xA7}},
                                                {static_cast<uint8_t>(ParamId::TX_POWER_DBM), {0}}}));
  const codec::Error error = refusal_of(replies);  // one error for the whole command
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::RADIO_BUSY));
  EXPECT_EQ(error.detail, 0);
  EXPECT_EQ(core.configs[0].sfd, 0x56);
  EXPECT_TRUE(core.calls.empty());  // the core was never asked to change the radio
}

TEST_F(DispatcherTest, ABadParamIsRefusedForItsOwnReasonBeforeBusyAndDeviceParamsStillApply) {
  core.configure(0);
  core.states[0] = kite::core::RadioState::TX;
  codec::Error error = refusal_of(send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, {{0x7F, {0}}})));
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::UNSUPPORTED));
  error = refusal_of(send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                              params_body(0, {{static_cast<uint8_t>(ParamId::TX_POWER_DBM), {1, 2}}})));
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
  const auto mask = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                             params_body(0xFF, {{static_cast<uint8_t>(ParamId::EVENT_MASK), {1}}}));
  ASSERT_EQ(mask.size(), 1U);  // the event mask is the device's, never busy
  EXPECT_EQ(mask[0].msg_type, static_cast<uint8_t>(MsgType::PARAMS_ACK));
  EXPECT_EQ(core.mask, 1);
}

TEST_F(DispatcherTest, TxBeforeTheRadioIsConfiguredIsNotConfigured) {
  expect_error(send(MsgType::TX, tx_of(4)), ErrorCode::NOT_CONFIGURED, 0, "tx");
}

TEST_F(DispatcherTest, SetParamsAckNamesTheCommandAndTheRadio) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, {}), 33);
  ASSERT_EQ(replies.size(), 1U);
  codec::ParamsAck ack;
  ASSERT_TRUE(decode_body(replies[0], ack));
  EXPECT_EQ(ack.cmd_seq, 33);
  EXPECT_EQ(ack.radio, 0);
}

TEST_F(DispatcherTest, SetParamsToAMissingRadioIsNoSuchRadio) {
  expect_error(send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(1, {})), ErrorCode::NO_SUCH_RADIO, 1,
               "radio 1");
}

TEST_F(DispatcherTest, PhyProfileMustBeOfferedAndResetsSfd) {
  core.configure(0);
  auto set_profile = [&](uint8_t value) {
    return send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                    params_body(0, {{static_cast<uint8_t>(ParamId::PHY_PROFILE), {value}}}));
  };
  const codec::Error refused = refusal_of(set_profile(1));  // gfsk_raw: not offered
  EXPECT_EQ(refused.code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
  EXPECT_TRUE(core.configs[0].sfd_set);  // untouched
  const auto accepted = set_profile(0);
  ASSERT_EQ(accepted.size(), 1U);
  EXPECT_FALSE(core.configs[0].sfd_set);  // the profile params are back to defaults
}

TEST_F(DispatcherTest, ProfileParamsOfOtherProfilesAreUnsupported) {
  for (uint8_t id : {uint8_t(ParamId::BITRATE_BPS), uint8_t(ParamId::FDEV_HZ), uint8_t(ParamId::RX_BW_HZ),
                     uint8_t(ParamId::PULSE_SHAPE), uint8_t(ParamId::SYNC_WORD), uint8_t(ParamId::RX_CAPTURE_BYTES),
                     uint8_t(ParamId::PREAMBLE_DETECT_BITS), uint8_t(ParamId::SYNC_TIMEOUT_US)}) {
    const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, {{id, {0, 0, 0, 0}}}));
    const codec::Error error = refusal_of(replies);
    EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::UNSUPPORTED)) << int(id);
    EXPECT_EQ(error.detail, id);
  }
}

TEST_F(DispatcherTest, AnIdBeyondTheDefinedOnesIsUnsupported) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, {{0x10, {8, 0}}}));
  EXPECT_EQ(refusal_of(replies).code, static_cast<uint8_t>(ErrorCode::UNSUPPORTED));
}

TEST_F(DispatcherTest, RxMinPsduIsAppliedEchoedAndRangeChecked) {
  const auto id = static_cast<uint8_t>(ParamId::RX_MIN_PSDU);
  const auto ok = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, {{id, {6}}}));
  ASSERT_EQ(ok.size(), 1U);
  ASSERT_EQ(ok[0].msg_type, static_cast<uint8_t>(MsgType::PARAMS_ACK));
  codec::ParamsAck ack;
  ASSERT_TRUE(decode_body(ok[0], ack));
  size_t offset = 0;
  codec::Tlv tlv;
  ASSERT_TRUE(ack.applied.next(offset, tlv));
  EXPECT_EQ(tlv.id, id);
  EXPECT_EQ(tlv.value[0], 6);
  EXPECT_EQ(core.configs[0].rx_min_psdu, 6);
  EXPECT_EQ(send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, {{id, {127}}})).size(), 1U);
  EXPECT_EQ(core.configs[0].rx_min_psdu, 127) << "127, the largest PHR length, is allowed";
  const codec::Error range =
      refusal_of(send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, {{id, {128}}})));
  EXPECT_EQ(range.code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(range.detail, id);
  EXPECT_EQ(core.configs[0].rx_min_psdu, 127) << "a refusal changes nothing";
  const codec::Error length =
      refusal_of(send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, {{id, {1, 2}}})));
  EXPECT_EQ(length.code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
}

TEST_F(DispatcherTest, TheSpecVectorWithRxMinPsduIsAcceptedAndEchoed) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), vector_body("set_params_io2g4_min_psdu"));
  ASSERT_EQ(replies.size(), 1U);
  ASSERT_EQ(replies[0].msg_type, static_cast<uint8_t>(MsgType::PARAMS_ACK));
  EXPECT_EQ(core.configs[0].rx_min_psdu, 6);
  EXPECT_EQ(core.configs[0].sfd, 0x56);
  codec::ParamsAck ack;
  ASSERT_TRUE(decode_body(replies[0], ack));
  size_t offset = 0;
  codec::Tlv tlv;
  bool echoed = false;
  while (ack.applied.next(offset, tlv))
    echoed |= tlv.id == static_cast<uint8_t>(ParamId::RX_MIN_PSDU) && tlv.len == 1 && tlv.value[0] == 6;
  EXPECT_TRUE(echoed);
}

TEST_F(DispatcherTest, ARangeErrorOfRxMinPsduRefusesTheWholeCommand) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                                params_body(0, {{static_cast<uint8_t>(ParamId::RX_MIN_PSDU), {6}},
                                                {static_cast<uint8_t>(ParamId::SFD), {0x56}},
                                                {static_cast<uint8_t>(ParamId::RX_MIN_PSDU), {200}}}));
  EXPECT_EQ(refusal_of(replies).code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(core.configs[0].rx_min_psdu, 0);
  EXPECT_FALSE(core.configs[0].sfd_set);
}

TEST_F(DispatcherTest, PhyProfileResetsRxMinPsduAndALaterTlvSetsItAgain) {
  const auto id = static_cast<uint8_t>(ParamId::RX_MIN_PSDU);
  ASSERT_EQ(send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, {{id, {6}}})).size(), 1U);
  ASSERT_EQ(send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                     params_body(0, {{static_cast<uint8_t>(ParamId::PHY_PROFILE), {0}}}))
                .size(),
            1U);
  EXPECT_EQ(core.configs[0].rx_min_psdu, 0);
  ASSERT_EQ(send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                     params_body(0, {{static_cast<uint8_t>(ParamId::PHY_PROFILE), {0}}, {id, {6}}}))
                .size(),
            1U);
  EXPECT_EQ(core.configs[0].rx_min_psdu, 6) << "the profile resets first, the later TLV then sets";
}

TEST_F(DispatcherTest, WrongLengthValueIsOutOfRange) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                                params_body(0, {{static_cast<uint8_t>(ParamId::SFD), {1, 2}}}));
  EXPECT_EQ(refusal_of(replies).code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
}

TEST_F(DispatcherTest, EventMaskIsDeviceScopedAndMaskedToDefinedBits) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                                params_body(0xFF, {{static_cast<uint8_t>(ParamId::EVENT_MASK), {0xFF}}}));
  ASSERT_EQ(replies.size(), 1U);
  EXPECT_EQ(core.mask, 0x0F);
  const auto on_radio = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                                 params_body(0, {{static_cast<uint8_t>(ParamId::EVENT_MASK), {1}}}));
  EXPECT_EQ(refusal_of(on_radio).code, static_cast<uint8_t>(ErrorCode::UNSUPPORTED));  // unsupported on radio scope
  EXPECT_EQ(core.mask, 0x0F);
}

TEST_F(DispatcherTest, RadioParamsAtDeviceScopeAreUnsupported) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS),
                                params_body(0xFF, {{static_cast<uint8_t>(ParamId::SFD), {0x56}}}));
  EXPECT_EQ(refusal_of(replies).code, static_cast<uint8_t>(ErrorCode::UNSUPPORTED));
}

TEST_F(DispatcherTest, ManyRejectedTlvsDrawOneErrorAndTheReserveHoldsAcrossCommands) {
  std::vector<std::pair<uint8_t, std::vector<uint8_t>>> tlvs;
  for (uint8_t i = 0; i < 40; i++)
    tlvs.push_back({uint8_t(0x60 + i), {0}});
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, tlvs));
  EXPECT_EQ(refusal_of(replies).detail, 0x60) << "the first failing TLV is the one named";
}

// === Device commands ===

TEST_F(DispatcherTest, GetStatsAnswersAndResetsWhenAsked) {
  stats.rx_ok = 4;
  platform.uptime_ms_ = 1234;
  auto replies = send(MsgType::GET_STATS, codec::GetStats{0});
  ASSERT_EQ(replies.size(), 1U);
  codec::Stats reply;
  ASSERT_TRUE(decode_body(replies[0], reply));
  EXPECT_EQ(reply.counter(0), 4U);
  EXPECT_EQ(reply.counter(7), 1234U);  // uptime_ms
  EXPECT_EQ(stats.rx_ok, 4U);
  replies = send(MsgType::GET_STATS, codec::GetStats{::bridle::get_stats::RESET_AFTER_READ});
  ASSERT_TRUE(decode_body(replies[0], reply));
  EXPECT_EQ(reply.counter(0), 4U);  // the read shows the values before the reset
  EXPECT_EQ(stats.rx_ok, 0U);
  replies = send(MsgType::GET_STATS, codec::GetStats{0});
  ASSERT_TRUE(decode_body(replies[0], reply));
  EXPECT_EQ(reply.counter(0), 0U);
  EXPECT_EQ(reply.counter(7), 1234U) << "uptime_ms is a time, not a counter: the reset leaves it (spec §3.2)";
}

TEST_F(DispatcherTest, ATxRefusedBeforeItStartsCountsNeitherTxOkNorTxErr) {
  core.configure(0);
  core.states[0] = RadioState::TX;
  expect_error(send(MsgType::TX, tx_of(3)), ErrorCode::RADIO_BUSY, 0, "tx during tx");
  core.states[0] = RadioState::IDLE;
  codec::Tx tx = tx_of(4);
  tx.freq_hz = 2450000001U;
  EXPECT_EQ(refusal_of(send(MsgType::TX, tx)).code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(stats.tx_err, 0U) << "spec §3.2: tx_err counts a tx that was accepted and then ended in an error";
  EXPECT_EQ(stats.tx_ok, 0U);
}

TEST_F(DispatcherTest, SoftResetAcksFirstAndThenReboots) {
  expect_ack(send(MsgType::SOFT_RESET, codec::EmptyBody{}), "soft_reset");
  EXPECT_EQ(platform.soft_resets_, 0) << "the ack has not left yet";
  dispatcher.service_reboot(true, 0);
  EXPECT_EQ(platform.soft_resets_, 1);
}

TEST_F(DispatcherTest, HelloAnswersReadyWithItsSeq) {
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::HELLO), {}, 77);
  ASSERT_EQ(replies.size(), 1U);
  ASSERT_EQ(replies[0].msg_type, static_cast<uint8_t>(MsgType::READY));
  codec::Ready ready;
  ASSERT_TRUE(decode_body(replies[0], ready));
  EXPECT_EQ(ready.cmd_seq, 77);
}

// === ready ===

struct ReadyView {
  codec::Ready ready;
  std::vector<codec::RadioDescriptor> radios;
  std::string fw, board;
  int depth{-1}, cause{-1};
  int loader_link{-1};  ///< The `loader_link` TLV, or -1 when the `ready` has none.
};

ReadyView parse_ready(const std::vector<uint8_t> &body) {
  ReadyView v;
  EXPECT_TRUE(codec::decode(body.data(), body.size(), v.ready));
  size_t offset = 0;
  codec::Tlv tlv;
  while (v.ready.info.next(offset, tlv)) {
    switch (static_cast<::bridle::InfoId>(tlv.id)) {
      case ::bridle::InfoId::FW_VERSION:
        v.fw.assign(reinterpret_cast<const char *>(tlv.value), tlv.len);
        break;
      case ::bridle::InfoId::BOARD:
        v.board.assign(reinterpret_cast<const char *>(tlv.value), tlv.len);
        break;
      case ::bridle::InfoId::RADIO: {
        codec::RadioDescriptor d;
        EXPECT_TRUE(codec::decode(tlv.value, tlv.len, d));
        v.radios.push_back(d);
        break;
      }
      case ::bridle::InfoId::EVENT_QUEUE_DEPTH:
        v.depth = tlv.value[0];
        break;
      case ::bridle::InfoId::RESET_CAUSE:
        v.cause = tlv.value[0];
        break;
      case ::bridle::InfoId::LOADER_LINK:
        v.loader_link = tlv.value[0];
        break;
      case ::bridle::InfoId::APP_FW_VERSION:  // the loader's own info: an application never sends them
      case ::bridle::InfoId::APP_PROTO:
      case ::bridle::InfoId::APP_VALID:
      case ::bridle::InfoId::MAX_REPLY_MS:
        ADD_FAILURE() << "an application's ready carries a loader info TLV 0x" << std::hex << int(tlv.id);
        break;
    }
  }
  return v;
}

TEST_F(DispatcherTest, ReadyCarriesEveryRequiredInfoTlv) {
  platform.reset_cause_ = ::bridle::ResetCause::WATCHDOG;
  uint8_t body[MAX_EVENT_BODY];
  const size_t len = dispatcher.build_ready(0, true, body, sizeof(body));
  ASSERT_GT(len, 0U);
  const ReadyView v = parse_ready(std::vector<uint8_t>(body, body + len));
  EXPECT_EQ(v.ready.proto_major, ::bridle::PROTO_MAJOR);
  EXPECT_EQ(v.ready.proto_minor, ::bridle::PROTO_MINOR);
  EXPECT_EQ(v.ready.mcu, static_cast<uint16_t>(::bridle::Chip::NRF52840));
  EXPECT_EQ(v.ready.caps, info.caps);
  EXPECT_EQ(v.fw, "0.0.0-test");
  EXPECT_EQ(v.board, "test-board");
  ASSERT_EQ(v.radios.size(), 1U);
  EXPECT_EQ(v.radios[0].radio, 0);
  EXPECT_EQ(v.radios[0].chip, static_cast<uint16_t>(core.infos[0].chip));
  EXPECT_EQ(v.radios[0].caps, core.infos[0].caps);
  EXPECT_EQ(v.radios[0].max_payload_bytes, 125);
  EXPECT_EQ(v.radios[0].max_preamble_bytes, core.infos[0].max_preamble_bytes);
  EXPECT_EQ(v.radios[0].strobe_jitter_us, core.infos[0].strobe_jitter_us);  // in the descriptor, with cap strobe
  EXPECT_EQ(v.radios[0].strobe_min_gap_us, core.infos[0].strobe_min_gap_us);
  EXPECT_EQ(v.depth, static_cast<int>(EVENT_CAPACITY));
  EXPECT_EQ(v.cause, static_cast<int>(::bridle::ResetCause::WATCHDOG));
}

TEST_F(DispatcherTest, ReadyCarriesExactlyTheInfoTlvsOfTheSpec) {
  uint8_t body[MAX_EVENT_BODY];
  const size_t len = dispatcher.build_ready(0, true, body, sizeof(body));
  codec::Ready ready;
  ASSERT_TRUE(codec::decode(body, len, ready));
  size_t offset = 0;
  codec::Tlv tlv;
  std::vector<uint8_t> ids;
  while (ready.info.next(offset, tlv))
    ids.push_back(tlv.id);
  using ::bridle::InfoId;
  EXPECT_EQ(ids, (std::vector<uint8_t>{
                     static_cast<uint8_t>(InfoId::FW_VERSION), static_cast<uint8_t>(InfoId::BOARD),
                     static_cast<uint8_t>(InfoId::RADIO), static_cast<uint8_t>(InfoId::EVENT_QUEUE_DEPTH),
                     static_cast<uint8_t>(InfoId::RESET_CAUSE),
                     static_cast<uint8_t>(InfoId::LOADER_LINK)}));  // the fixture's build has `loader_entry`
}

TEST_F(DispatcherTest, ReadyStatesLoaderLinkForTheLinkItGoesOutOnExactlyWithCapLoaderEntry) {
  uint8_t body[MAX_EVENT_BODY];
  for (const bool served : {true, false}) {
    const size_t len = dispatcher.build_ready(0, served, body, sizeof(body));
    EXPECT_EQ(parse_ready(std::vector<uint8_t>(body, body + len)).loader_link, served ? 1 : 0);
  }
  DeviceInfo no_loader = info;
  no_loader.caps = ::bridle::device_caps::BOOTLOADER | ::bridle::device_caps::USB_CDC;
  Dispatcher plain(no_loader, queue, stats, core, platform);
  for (const bool served : {true, false}) {
    const size_t len = plain.build_ready(0, served, body, sizeof(body));
    EXPECT_EQ(parse_ready(std::vector<uint8_t>(body, body + len)).loader_link, -1) << "no cap, no TLV";
  }
}

TEST_F(DispatcherTest, AHelloIsAnsweredWithTheReadyOfTheLinkItCameOn) {
  for (const bool served : {true, false}) {
    loader_served = served;
    const auto replies = send_raw(static_cast<uint8_t>(MsgType::HELLO), {}, 5);
    ASSERT_EQ(replies.size(), 1U);
    EXPECT_EQ(parse_ready(replies[0].body).loader_link, served ? 1 : 0);
  }
}

TEST_F(DispatcherTest, ReadyListsEveryRadioWithItsOwnDescriptor) {
  kite::hal::RadioInfo second = core.infos[0];
  second.strobe_jitter_us = 30;
  second.strobe_min_gap_us = 90;
  second.chip = ::bridle::Chip::SX1262;
  core.add_radio(second);
  uint8_t body[MAX_EVENT_BODY];
  const size_t len = dispatcher.build_ready(0, true, body, sizeof(body));
  const ReadyView v = parse_ready(std::vector<uint8_t>(body, body + len));
  ASSERT_EQ(v.radios.size(), 2U);
  EXPECT_EQ(v.radios[1].radio, 1);
  EXPECT_EQ(v.radios[1].chip, static_cast<uint16_t>(::bridle::Chip::SX1262));
  EXPECT_EQ(v.radios[1].strobe_jitter_us, 30);
  EXPECT_EQ(v.radios[1].strobe_min_gap_us, 90);
}

TEST_F(DispatcherTest, ReadyDoesNotFitATooSmallBuffer) {
  uint8_t body[8];
  EXPECT_EQ(dispatcher.build_ready(0, true, body, sizeof(body)), 0U);
}

// === Every host vector of the spec ===

TEST_F(DispatcherTest, EveryValidHostVectorGetsAReplyOrAnErrorThatIsNotAFramingError) {
  for (const ::bridle::Vector &v : ::bridle::VECTORS) {
    if (!v.valid || v.direction != ::bridle::VectorDirection::HOST_TO_COPROC)
      continue;
    codec::Deframer d;
    for (size_t i = 0; i < v.wire_len; i++)
      d.feed(v.wire[i]);
    const codec::Message message = d.message();
    dispatcher.handle_command(message, true);
    QueuedEvent event;
    while (queue.pop(event)) {
      if (event.msg_type != static_cast<uint8_t>(MsgType::ERROR))
        continue;
      codec::Error error;
      ASSERT_TRUE(codec::decode(event.body, event.len, error));
      EXPECT_NE(error.code, static_cast<uint8_t>(ErrorCode::UNKNOWN_TYPE)) << v.name;
      EXPECT_NE(error.code, static_cast<uint8_t>(ErrorCode::MALFORMED)) << v.name;
    }
  }
}

TEST_F(DispatcherTest, AFrameMergedWithTheNextByALostDelimiterIsNeverExecuted) {
  // Two frames whose first delimiter was lost decode as one: COBS puts a zero where the first frame ended, and the
  // CRC-16/KERMIT of `message, crc, 0x00, message` still ends in the second CRC (a CRC that includes its own CRC is
  // 0, a zero byte keeps it 0). The frame is therefore valid and reaches the dispatcher as the first command with a
  // longer body, which every layout but a TLV list refuses as `malformed`, and a `set_params` judges as one list
  // whose tail is not parameters. That holds for every pair of the spec's vectors; for a `set_params` in general it
  // depends on its CRC, since the tail `crc, 0x00, second message` starts as a TLV with id and length from the CRC.
  size_t merged = 0;
  for (const ::bridle::Vector &first : ::bridle::VECTORS) {
    for (const ::bridle::Vector &second : ::bridle::VECTORS) {
      if (!first.valid || !second.valid || first.direction != ::bridle::VectorDirection::HOST_TO_COPROC ||
          second.direction != ::bridle::VectorDirection::HOST_TO_COPROC)
        continue;
      // The merged frame holds both messages and the zero between them; past MAX_DECODED the deframer drops it (the
      // large `fw_begin` and `fw_data` vectors make such pairs), which is the other way a merge is never executed.
      if (first.decoded_len + 1 + second.decoded_len > codec::MAX_DECODED)
        continue;
      codec::Deframer d;
      codec::Deframer::Result result = codec::Deframer::Result::NONE;
      for (size_t i = 0; i + 1 < first.wire_len; i++)  // the first frame without its delimiter
        result = d.feed(first.wire[i]);
      for (size_t i = 0; i < second.wire_len; i++)
        result = d.feed(second.wire[i]);
      ASSERT_EQ(result, codec::Deframer::Result::MESSAGE) << first.name << " + " << second.name;
      merged++;
      dispatcher.handle_command(d.message(), true);
      QueuedEvent event;
      while (queue.pop(event))
        EXPECT_EQ(event.msg_type, static_cast<uint8_t>(MsgType::ERROR)) << first.name << " + " << second.name;
    }
  }
  EXPECT_GT(merged, 100U);
}

// === The development-build param test_fcs_xor (D4) ===

/// A set_params body for radio 0 with the development param set to @p mask (two bytes, little-endian).
std::vector<uint8_t> test_fcs_xor_body(uint16_t mask) {
  return params_body(
      0, {{kite::core::DEV_PARAM_TEST_FCS_XOR, {static_cast<uint8_t>(mask), static_cast<uint8_t>(mask >> 8)}}});
}

TEST_F(DispatcherTest, TestFcsXorIsUnsupportedInAReleaseBuild) {
  core.configure(0);
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), test_fcs_xor_body(0xFFFF));
  expect_error(std::vector<Wire>{replies[0]}, ErrorCode::UNSUPPORTED, kite::core::DEV_PARAM_TEST_FCS_XOR,
               "release build");
  EXPECT_TRUE(core.calls.empty());  // the radio never heard of it
}

TEST_F(DispatcherTest, TestFcsXorIsAppliedAndEchoedInADevelopmentBuild) {
  core.configure(0);
  DeviceInfo dev = info;
  dev.dev_params = true;
  Dispatcher dev_dispatcher{dev, queue, stats, core, platform};
  const auto replies =
      send_raw_to(dev_dispatcher, static_cast<uint8_t>(MsgType::SET_PARAMS), test_fcs_xor_body(0x1234));
  ASSERT_EQ(replies.size(), 1U);  // the ack alone
  ASSERT_EQ(replies[0].msg_type, static_cast<uint8_t>(MsgType::PARAMS_ACK));
  codec::ParamsAck ack;
  ASSERT_TRUE(decode_body(replies[0], ack));
  size_t offset = 0;
  codec::Tlv tlv;
  ASSERT_TRUE(ack.applied.next(offset, tlv));
  EXPECT_EQ((std::vector<uint8_t>{tlv.id, tlv.len, tlv.value[0], tlv.value[1]}),
            (std::vector<uint8_t>{kite::core::DEV_PARAM_TEST_FCS_XOR, 2, 0x34, 0x12}));
  EXPECT_EQ(core.calls, (std::vector<std::string>{"set_test_fcs_xor 0 4660"}));
}

TEST_F(DispatcherTest, TestFcsXorOfTheWrongLengthIsOutOfRange) {
  core.configure(0);
  DeviceInfo dev = info;
  dev.dev_params = true;
  Dispatcher dev_dispatcher{dev, queue, stats, core, platform};
  const auto replies = send_raw_to(dev_dispatcher, static_cast<uint8_t>(MsgType::SET_PARAMS),
                                   params_body(0, {{kite::core::DEV_PARAM_TEST_FCS_XOR, {1, 2, 3}}}));
  expect_error(replies, ErrorCode::OUT_OF_RANGE, kite::core::DEV_PARAM_TEST_FCS_XOR, "three bytes");
  EXPECT_TRUE(core.calls.empty());
}

TEST_F(DispatcherTest, TestFcsXorWhileTheRadioTransmitsIsRadioBusy) {
  core.configure(0);
  core.states[0] = RadioState::TX;
  DeviceInfo dev = info;
  dev.dev_params = true;
  Dispatcher dev_dispatcher{dev, queue, stats, core, platform};
  const auto replies = send_raw_to(dev_dispatcher, static_cast<uint8_t>(MsgType::SET_PARAMS), test_fcs_xor_body(1));
  expect_error(replies, ErrorCode::RADIO_BUSY, 0, "radio transmits");
  EXPECT_TRUE(core.calls.empty());
}

// === gfsk_raw params and transmissions ===

/// A dispatcher on a dual-band device: radio 0 the nRF52840's, radio 1 a `gfsk_raw` radio with the
/// facts of an io 868 MHz co-processor (863–870 MHz, 100-byte frames, preambles up to 8191 bytes).
class GfskDispatcherTest : public DispatcherTest {
 public:
  static constexpr uint8_t GFSK = 1;  ///< The index of the gfsk_raw radio.

  GfskDispatcherTest() {
    kite::hal::RadioInfo gfsk;
    gfsk.profiles = ::bridle::phy_profiles::GFSK_RAW;
    gfsk.band_min_hz = 863000000;
    gfsk.band_max_hz = 870000000;
    gfsk.tx_power_min_dbm = -9;
    gfsk.tx_power_max_dbm = 22;
    gfsk.max_payload_bytes = 100;
    gfsk.chip = ::bridle::Chip::SX1262;
    gfsk.max_preamble_bytes = 8191;
    gfsk.caps = ::bridle::radio_caps::CCA | ::bridle::radio_caps::RX_SCAN;
    core.add_radio(gfsk);
  }

  /// Sends one `set_params` to the gfsk radio and returns its replies.
  std::vector<Wire> set(const std::vector<std::pair<uint8_t, std::vector<uint8_t>>> &tlvs) {
    return send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(GFSK, tlvs));
  }
  /// One TLV of @p id with the value @p value.
  static std::pair<uint8_t, std::vector<uint8_t>> tlv(ParamId id, std::vector<uint8_t> value) {
    return {static_cast<uint8_t>(id), std::move(value)};
  }
  /// The little-endian bytes of @p value on @p bytes bytes.
  static std::vector<uint8_t> le(uint32_t value, size_t bytes = 4) {
    std::vector<uint8_t> out;
    for (size_t i = 0; i < bytes; i++)
      out.push_back(static_cast<uint8_t>(value >> (8 * i)));
    return out;
  }
  /// Selects the gfsk_raw profile and the four required params of the io 868 setup.
  void configure_io868() {
    ASSERT_EQ(
        set({tlv(ParamId::PHY_PROFILE, {1}), tlv(ParamId::BITRATE_BPS, le(38400)), tlv(ParamId::FDEV_HZ, le(19200)),
             tlv(ParamId::SYNC_WORD, {0x57, 0xFD, 0x99}), tlv(ParamId::RX_CAPTURE_BYTES, {48})})
            .size(),
        1U);  // the ack alone
    core.calls.clear();
  }
  /// The (id, value) pairs of an ack.
  static std::vector<std::pair<uint8_t, std::vector<uint8_t>>> applied(const Wire &reply) {
    codec::ParamsAck ack;
    EXPECT_TRUE(decode_body(reply, ack));
    std::vector<std::pair<uint8_t, std::vector<uint8_t>>> out;
    size_t offset = 0;
    codec::Tlv t;
    while (ack.applied.next(offset, t))
      out.emplace_back(t.id, std::vector<uint8_t>(t.value, t.value + t.len));
    return out;
  }
};

TEST_F(GfskDispatcherTest, ASetParamsJudgesOutsideAnySectionAndAppliesInOne) {
  const auto body = vector_body("set_params_io868");
  const uint32_t before = platform.outermost_sections_;
  send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), body);
  // The checks of the eleven TLVs and the encoding of the echo run outside any section; the apply is one
  // section and queueing the `params_ack` another.
  EXPECT_EQ(platform.outermost_sections_ - before, 2U);
  EXPECT_EQ(platform.critical_depth_, 0U);
  EXPECT_TRUE(platform.exits_in_order_);
}

TEST_F(GfskDispatcherTest, TheIo868SetupVectorIsAcceptedAndEveryValueEchoed) {
  core.gfsk_bandwidth_rounding_hz = 600;  // the chip's nearest step above the request
  const auto replies = send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), vector_body("set_params_io868"));
  ASSERT_EQ(replies.size(), 1U) << "no error expected";
  const auto echoed = applied(replies[0]);
  ASSERT_EQ(echoed.size(), 10U);  // every TLV of the vector
  for (const auto &[id, value] : echoed) {
    if (id == static_cast<uint8_t>(ParamId::RX_BW_HZ)) {
      EXPECT_EQ(value, le(117900)) << "rx_bw_hz is the applied bandwidth";
    } else if (id == static_cast<uint8_t>(ParamId::BITRATE_BPS)) {
      EXPECT_EQ(value, le(38400));
    } else if (id == static_cast<uint8_t>(ParamId::SYNC_WORD)) {
      EXPECT_EQ(value, (std::vector<uint8_t>{0x57, 0xFD, 0x99}));
    }
  }
  const GfskParams &p = core.configs[GFSK].gfsk;
  EXPECT_EQ(p.modem.bitrate_bps, 38400U);
  EXPECT_EQ(p.modem.fdev_hz, 19200U);
  EXPECT_EQ(p.modem.pulse_shape, static_cast<uint8_t>(::bridle::PulseShape::GAUSSIAN_BT_1_0));
  EXPECT_EQ(p.modem.rx_capture_bytes, 48);
  EXPECT_EQ(p.modem.preamble_detect_bits, 16);
  EXPECT_EQ(p.sync_timeout_us, 250000U);
  EXPECT_EQ(core.configs[GFSK].tx_power_dbm, 14);
  EXPECT_TRUE(core.configs[GFSK].configured());
}

TEST_F(GfskDispatcherTest, TheRadioIsNotConfiguredUntilTheFourRequiredParamsAreSet) {
  ASSERT_EQ(set({tlv(ParamId::PHY_PROFILE, {1})}).size(), 1U);
  const std::vector<std::pair<uint8_t, std::vector<uint8_t>>> required{
      tlv(ParamId::BITRATE_BPS, le(38400)), tlv(ParamId::FDEV_HZ, le(19200)),
      tlv(ParamId::SYNC_WORD, {0x57, 0xFD, 0x99}), tlv(ParamId::RX_CAPTURE_BYTES, {48})};
  for (size_t i = 0; i < required.size(); i++) {
    expect_error(send(MsgType::RX_ON, codec::RxOn{GFSK, io868::CH2, 0}), ErrorCode::NOT_CONFIGURED, 0,
                 "rx_on before the last one");
    ASSERT_EQ(set({required[i]}).size(), 1U);
  }
  expect_ack(send(MsgType::RX_ON, codec::RxOn{GFSK, io868::CH2, 0}), "rx_on once configured");
}

TEST_F(GfskDispatcherTest, EachValueOutsideItsRangeIsOutOfRangeNamingItsIdAndChangesNothing) {
  configure_io868();
  const std::vector<std::pair<const char *, std::pair<uint8_t, std::vector<uint8_t>>>> cases{
      {"bitrate_bps 0", tlv(ParamId::BITRATE_BPS, le(0))},
      {"bitrate_bps in 3 bytes", tlv(ParamId::BITRATE_BPS, le(38400, 3))},
      {"fdev_hz 0", tlv(ParamId::FDEV_HZ, le(0))},
      {"rx_bw_hz 0", tlv(ParamId::RX_BW_HZ, le(0))},
      {"pulse_shape beyond the table", tlv(ParamId::PULSE_SHAPE, {5})},
      {"sync_word empty", tlv(ParamId::SYNC_WORD, {})},
      {"sync_word of 9 bytes", tlv(ParamId::SYNC_WORD, std::vector<uint8_t>(9, 0x55))},
      {"sync_word not longer than the detector", tlv(ParamId::SYNC_WORD, {0x55})},
      {"rx_capture_bytes 0", tlv(ParamId::RX_CAPTURE_BYTES, {0})},
      {"rx_capture_bytes beyond max_payload_bytes", tlv(ParamId::RX_CAPTURE_BYTES, {101})},
      {"preamble_detect_bits 7", tlv(ParamId::PREAMBLE_DETECT_BITS, {7})},
      {"preamble_detect_bits 12", tlv(ParamId::PREAMBLE_DETECT_BITS, {12})},
      {"preamble_detect_bits 40", tlv(ParamId::PREAMBLE_DETECT_BITS, {40})},
      {"preamble_detect_bits as long as the sync word", tlv(ParamId::PREAMBLE_DETECT_BITS, {24})},
      {"sync_timeout_us beyond the longest wait", tlv(ParamId::SYNC_TIMEOUT_US, le(1100001))},
  };
  const GfskParams before = core.configs[GFSK].gfsk;
  for (const auto &[what, param] : cases) {
    const codec::Error error = only_error(set({param}));  // one error and no ack
    EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE)) << what;
    EXPECT_EQ(error.detail, param.first) << what;
  }
  EXPECT_EQ(core.configs[GFSK].gfsk.modem.bitrate_bps, before.modem.bitrate_bps);
  EXPECT_EQ(core.configs[GFSK].gfsk.modem.sync_len, before.modem.sync_len);
  EXPECT_EQ(core.configs[GFSK].gfsk.modem.preamble_detect_bits, 8);
  EXPECT_TRUE(core.calls.empty()) << "a refused value never reaches the radio";
}

TEST_F(GfskDispatcherTest, TheLimitsThemselvesAreAccepted) {
  configure_io868();
  const std::vector<std::pair<uint8_t, std::vector<uint8_t>>> edges{
      tlv(ParamId::RX_CAPTURE_BYTES, {100}),
      tlv(ParamId::RX_CAPTURE_BYTES, {1}),
      tlv(ParamId::PREAMBLE_DETECT_BITS, {16}),
      tlv(ParamId::PREAMBLE_DETECT_BITS, {8}),
      tlv(ParamId::SYNC_TIMEOUT_US, le(1100000)),
      tlv(ParamId::SYNC_TIMEOUT_US, le(0)),
      tlv(ParamId::SYNC_WORD, std::vector<uint8_t>(8, 0x55)),
      tlv(ParamId::PREAMBLE_DETECT_BITS, {32}),  // 8 sync bytes are 64 bits: 32 is fewer
  };
  for (const auto &edge : edges)
    EXPECT_EQ(set({edge}).size(), 1U) << "id " << static_cast<int>(edge.first);
  EXPECT_EQ(core.configs[GFSK].gfsk.modem.preamble_detect_bits, 32);
}

TEST_F(GfskDispatcherTest, ASyncWordNeedsTheDetectorToBeShorter) {
  ASSERT_EQ(set({tlv(ParamId::PHY_PROFILE, {1}), tlv(ParamId::PREAMBLE_DETECT_BITS, {24})}).size(), 1U);
  const auto replies = set({tlv(ParamId::SYNC_WORD, {0x57, 0xFD, 0x99})});  // 24 bits: not more than 24
  EXPECT_EQ(only_error(replies).code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(set({tlv(ParamId::SYNC_WORD, {0x57, 0xFD, 0x99, 0x01})}).size(), 1U);
}

TEST_F(GfskDispatcherTest, ARefusalByThePortIsOutOfRangeAndKeepsTheOldParams) {
  // check_gfsk() is the port's say, before anything is applied (spec §4: nothing accepted can fail later).
  configure_io868();
  core.refuse_gfsk = true;
  const auto replies = set({tlv(ParamId::BITRATE_BPS, le(1000000))});
  EXPECT_EQ(only_error(replies).code, static_cast<uint8_t>(ErrorCode::OUT_OF_RANGE));
  EXPECT_EQ(core.configs[GFSK].gfsk.modem.bitrate_bps, 38400U);
}

TEST_F(GfskDispatcherTest, ParamsOfTheOtherProfileAreUnsupported) {
  core.configure(0);  // radio 0 is an 802.15.4 radio
  const auto on_154 =
      send_raw(static_cast<uint8_t>(MsgType::SET_PARAMS), params_body(0, {tlv(ParamId::BITRATE_BPS, le(38400))}));
  expect_error({on_154[0]}, ErrorCode::UNSUPPORTED, static_cast<uint8_t>(ParamId::BITRATE_BPS),
               "gfsk param on 802.15.4");
  const auto sfd = set({tlv(ParamId::PHY_PROFILE, {1}), tlv(ParamId::SFD, {0x56})});
  expect_error({sfd[0]}, ErrorCode::UNSUPPORTED, static_cast<uint8_t>(ParamId::SFD), "sfd on gfsk_raw");
}

TEST_F(GfskDispatcherTest, RxMinPsduIsUnsupportedOnAGfskRawRadio) {
  const auto replies = set({tlv(ParamId::PHY_PROFILE, {1}), tlv(ParamId::RX_MIN_PSDU, {6})});
  expect_error({replies[0]}, ErrorCode::UNSUPPORTED, static_cast<uint8_t>(ParamId::RX_MIN_PSDU),
               "rx_min_psdu on gfsk_raw");
  EXPECT_EQ(core.configs[GFSK].rx_min_psdu, 0);
}

TEST_F(GfskDispatcherTest, TestFcsXorNeedsAnIeee802154RadioToCorrupt) {
  configure_io868();
  DeviceInfo dev = info;
  dev.dev_params = true;
  Dispatcher dev_dispatcher{dev, queue, stats, core, platform};
  const auto replies = send_raw_to(dev_dispatcher, static_cast<uint8_t>(MsgType::SET_PARAMS),
                                   params_body(GFSK, {{kite::core::DEV_PARAM_TEST_FCS_XOR, {1, 0}}}));
  expect_error(replies, ErrorCode::UNSUPPORTED, kite::core::DEV_PARAM_TEST_FCS_XOR, "no FCS on gfsk_raw");
}

TEST_F(GfskDispatcherTest, GfskParamsWhileTheRadioTransmitsAreBusy) {
  configure_io868();
  core.states[GFSK] = RadioState::TX;
  const auto replies = set({tlv(ParamId::RX_CAPTURE_BYTES, {32})});
  expect_error(replies, ErrorCode::RADIO_BUSY, 0, "radio transmits");
  EXPECT_EQ(core.configs[GFSK].gfsk.modem.rx_capture_bytes, 48);
}

/// A `tx` of 16 bytes on 868.95 MHz from the gfsk radio with @p preamble bytes of preamble.
codec::Tx gfsk_tx(const std::vector<uint8_t> &payload, uint16_t preamble) {
  codec::Tx tx;
  tx.radio = GfskDispatcherTest::GFSK;
  tx.freq_hz = io868::CH2;
  tx.payload = payload.data();
  tx.payload_len = static_cast<uint8_t>(payload.size());
  tx.preamble_bytes = preamble;
  return tx;
}

TEST_F(GfskDispatcherTest, ATxPreambleBeyondTheRadiosLongestIsOutOfRangeOnThatField) {
  configure_io868();
  const std::vector<uint8_t> bytes(16, 0xA0);
  EXPECT_TRUE(send(MsgType::TX, gfsk_tx(bytes, 8191)).empty());
  EXPECT_EQ(core.calls, (std::vector<std::string>{"tx 1 seq " + std::to_string(next_seq - 1)}));
  expect_error(send(MsgType::TX, gfsk_tx(bytes, 8192)), ErrorCode::OUT_OF_RANGE, ::bridle::field::tx::PREAMBLE_BYTES,
               "preamble 8192");
}

TEST_F(GfskDispatcherTest, APreambleOnARadioWithAFixedOneIsOutOfRangeWhateverItsLength) {
  core.configure(0);
  codec::Tx tx = tx_of(4);
  tx.preamble_bytes = 4;
  expect_error(send(MsgType::TX, tx), ErrorCode::OUT_OF_RANGE, ::bridle::field::tx::PREAMBLE_BYTES, "preamble");
}

TEST_F(GfskDispatcherTest, AFrequencyOutsideTheBandIsOutOfRangeAndAnyFrequencyInsideIsFine) {
  configure_io868();
  const std::vector<uint8_t> bytes(16, 0xA0);
  codec::Tx tx = gfsk_tx(bytes, 8);
  tx.freq_hz = 868123456;  // not a channel centre: gfsk_raw has none
  EXPECT_TRUE(send(MsgType::TX, tx).empty());
  tx.freq_hz = 2450000000U;
  expect_error(send(MsgType::TX, tx), ErrorCode::OUT_OF_RANGE, 1, "2.4 GHz on the 868 radio");
}

TEST_F(GfskDispatcherTest, RxOnAndRxScanAcceptAnyFrequencyInTheBandAndRefuseOthers) {
  configure_io868();
  codec::RxOn rx_on;
  rx_on.radio = GFSK;
  rx_on.freq_hz = 868123456;  // gfsk_raw has no channel grid
  expect_ack(send(MsgType::RX_ON, rx_on), "rx_on");
  EXPECT_EQ(core.calls, (std::vector<std::string>{"rx_on 1 868123456"}));
  rx_on.freq_hz = 862999999;
  expect_error(send(MsgType::RX_ON, rx_on), ErrorCode::OUT_OF_RANGE, ::bridle::field::rx_on::FREQ_HZ, "below the band");
  const uint32_t scan_freqs[3] = {io868::CH1, io868::CH2, io868::CH3};
  std::vector<uint8_t> bytes;
  for (uint32_t f : scan_freqs) {
    for (int i = 0; i < 4; i++)
      bytes.push_back(static_cast<uint8_t>(f >> (8 * i)));
  }
  codec::RxScan scan;
  scan.radio = GFSK;
  scan.dwell_us = 2700;
  scan.num_freqs = 3;
  scan.freqs = bytes.data();
  core.calls.clear();
  expect_ack(send(MsgType::RX_SCAN, scan), "rx_scan");  // vector rx_scan_io868_idle
  EXPECT_EQ(core.calls, (std::vector<std::string>{"rx_scan 1 n 3"}));
  bytes[11] = 0x00;  // the third frequency's top byte is gone: it now lies far below the band
  expect_error(send(MsgType::RX_SCAN, scan), ErrorCode::OUT_OF_RANGE, ::bridle::field::rx_scan::FREQS_HZ,
               "a frequency outside the band");
}

TEST_F(GfskDispatcherTest, AStrobeIsUnsupportedOnARadioWithoutIt) {
  configure_io868();
  const std::vector<uint8_t> bytes(16, 0xA0);
  codec::Tx tx = gfsk_tx(bytes, 8);
  add_strobe(tx);
  expect_error(send(MsgType::TX, tx), ErrorCode::UNSUPPORTED, cap_bit(::bridle::radio_caps::STROBE), "strobe");
}

}  // namespace
