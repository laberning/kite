/// @file kite_core_test.cpp
/// @brief `core/kite_core.h`: radios added in order, single-radio activity, events reaching the
/// radio they name, and a command-to-`rx_frame` round trip over a link.
/// @ingroup kite_tests

#include "core/kite_core.h"

#include "core/profile_802154.h"

#include "support/fake_hal.h"
#include "support/io868.h"
#include "support/wire.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::core;
using namespace kite::test;
namespace codec = kite::codec;
namespace hal = kite::hal;
using ::bridle::MsgType;
using ::bridle::ParamId;

constexpr uint32_t CH20 = 2450000000U;
constexpr uint32_t CH25 = 2475000000U;

/// A core with two fake radios and one link, on a device with the given capabilities.
class KiteCoreTest : public ::testing::Test {
 public:
  explicit KiteCoreTest(uint32_t caps = 0)
      : core(DeviceInfo{"0.0.0-test", "test-board", ::bridle::Chip::NRF52840, caps}, platform) {
    core.add_radio(chip0);
    core.add_radio(chip1);
    core.add_link(link);
    for (uint8_t i = 0; i < 2; i++) {
      core.set_profile(i, ::bridle::PhyProfile::IEEE802154_OQPSK_250K);
      core.set_sfd(i, 0x56);
    }
  }

  FakePlatform platform;
  FakeRadio chip0;
  FakeRadio chip1;
  FakeLink link;
  KiteCore core;

  /// A `tx` of a few bytes on channel 20 from radio @p radio.
  static codec::Tx make_tx(uint8_t radio) {
    static const uint8_t payload[] = {1, 2, 3};
    codec::Tx tx;
    tx.radio = radio;
    tx.freq_hz = CH20;
    tx.payload = payload;
    tx.payload_len = sizeof(payload);
    return tx;
  }
};

/// The same on a device that runs its radios at the same time.
class ConcurrentKiteCoreTest : public KiteCoreTest {
 public:
  ConcurrentKiteCoreTest() : KiteCoreTest(::bridle::device_caps::CONCURRENT_RADIOS) {}
};

// === Radios ===

TEST_F(KiteCoreTest, AddRadio_NumbersInCallOrderAndAttachesEachToTheCore) {
  EXPECT_EQ(core.radio_count(), 2U);
  EXPECT_EQ(chip0.index(), 0U);
  EXPECT_EQ(chip1.index(), 1U);
  EXPECT_EQ(chip1.events(), &core);
}

TEST_F(KiteCoreTest, AddRadio_BeyondTheMaximumIsRefused) {
  FakeRadio extra;
  EXPECT_EQ(core.add_radio(extra), HostLinks::NO_LINK);
  EXPECT_EQ(core.radio_count(), 2U);
}

TEST_F(KiteCoreTest, Params_ReachTheRadioTheyNameOnly) {
  EXPECT_EQ(core.config(1).sfd, 0x56);
  core.set_sfd(1, 0xA7);
  EXPECT_EQ(core.config(1).sfd, 0xA7);
  EXPECT_EQ(core.config(0).sfd, 0x56);
  EXPECT_EQ(chip1.sfd_, 0xA7);
  EXPECT_EQ(chip0.sfd_, 0x56);
}

TEST_F(KiteCoreTest, EventMask_StartsClearAndIsSharedByTheRadios) {
  EXPECT_EQ(core.event_mask(), 0);
  core.set_event_mask(::bridle::event_mask::RX_START);
  core.rx_on(1, CH20, false);
  chip1.events()->on_frame_start(1, 100, ieee802154::rx_end_deadline_us(100, 16), 16);
  EXPECT_EQ(core.queue().size(), 1U);
}

// === Single-radio activity (spec §9) ===

TEST_F(KiteCoreTest, SingleRadio_RxOnIdlesTheOtherRadio) {
  core.rx_on(0, CH20, false);
  core.rx_on(1, CH20, false);
  EXPECT_EQ(core.state(0), RadioState::IDLE);
  EXPECT_EQ(core.state(1), RadioState::RX);
  EXPECT_FALSE(chip0.receiving_);
}

TEST_F(KiteCoreTest, SingleRadio_TxIdlesTheOtherRadio) {
  core.rx_on(0, CH20, false);
  core.tx(1, 5, make_tx(1));
  EXPECT_EQ(core.state(0), RadioState::IDLE);
  EXPECT_EQ(core.state(1), RadioState::TX);
}

TEST_F(KiteCoreTest, SingleRadio_RxScanIdlesTheOtherRadioAndScansOnTheNamedOne) {
  core.rx_on(0, CH20, false);
  const uint8_t freqs[8] = {0x40, 0x90, 0x8A, 0x90, 0x80, 0x08, 0x92, 0x90};  // 2425 MHz, 2450 MHz
  codec::RxScan scan;
  scan.radio = 1;
  scan.dwell_us = 1000;
  scan.hold_us = 0;
  scan.num_freqs = 2;
  scan.freqs = freqs;
  core.rx_scan(1, scan);
  EXPECT_EQ(core.state(0), RadioState::IDLE);
  EXPECT_EQ(core.state(1), RadioState::SCAN);
  EXPECT_EQ(chip1.freq_hz_, scan.freq(0));
  platform.advance(1000);
  EXPECT_EQ(chip1.freq_hz_, scan.freq(1));  // the timer hops the radio that scans
}

TEST_F(KiteCoreTest, SingleRadio_IdleLeavesTheOtherAlone) {
  core.rx_on(0, CH20, false);
  core.idle(1);
  EXPECT_EQ(core.state(0), RadioState::RX);
}

TEST_F(ConcurrentKiteCoreTest, Concurrent_RadiosKeepReceivingTogether) {
  core.rx_on(0, CH20, false);
  core.rx_on(1, CH20, false);
  core.tx(1, 5, make_tx(1));
  EXPECT_EQ(core.state(0), RadioState::RX);
  EXPECT_EQ(core.state(1), RadioState::TX);
}

// === Two profiles ===

/// A dual-band core: radio 0 an 802.15.4 radio, radio 1 a `gfsk_raw` radio (the spec's
/// `ready_dual_band`), both configured.
class DualBandKiteCoreTest : public ::testing::Test {
 public:
  DualBandKiteCoreTest() : core(DeviceInfo{"0.0.0-test", "test-board", ::bridle::Chip::NRF52840, 0}, platform) {
    core.add_radio(chip0);
    core.add_radio(chip1);
    core.set_profile(0, ::bridle::PhyProfile::IEEE802154_OQPSK_250K);
    core.set_sfd(0, 0x56);
    core.set_profile(1, ::bridle::PhyProfile::GFSK_RAW);
    const GfskParams wanted = io868::params();
    GfskParams applied;
    EXPECT_TRUE(core.check_gfsk(1, wanted, applied));
    core.set_gfsk(1, applied);
  }

  FakePlatform platform;
  FakeRadio chip0;
  FakeRadio chip1;
  KiteCore core;
};

TEST_F(DualBandKiteCoreTest, SetGfskReachesTheRadioItNamesOnly) {
  EXPECT_EQ(core.state(1), RadioState::IDLE);
  EXPECT_EQ(chip1.gfsk_requests_.size(), 1U);
  EXPECT_TRUE(chip0.gfsk_requests_.empty());
  EXPECT_EQ(core.config(1).gfsk.modem.rx_capture_bytes, 48);
}

TEST_F(DualBandKiteCoreTest, SingleRadioActivity_TheRadioAddressedLastReceivesAndTheOtherIdles) {
  core.rx_on(0, CH20, false);
  core.rx_on(1, io868::CH2, false);
  EXPECT_EQ(core.state(0), RadioState::IDLE);
  EXPECT_EQ(core.state(1), RadioState::RX);
  core.rx_on(0, CH20, false);
  EXPECT_EQ(core.state(0), RadioState::RX);
  EXPECT_EQ(core.state(1), RadioState::IDLE);
  EXPECT_FALSE(chip1.receiving_);
}

TEST_F(DualBandKiteCoreTest, APreambleReachesTheRadioItNamesAndHoldsItsRetune) {
  core.rx_on(1, io868::CH2, false);
  chip1.events()->on_preamble(1, 100);
  EXPECT_EQ(core.state(1), RadioState::RECEIVING);
  EXPECT_EQ(core.state(0), RadioState::IDLE);
  core.rx_on(1, io868::CH3, false);
  EXPECT_FALSE(chip1.receive_freqs_.empty() && chip1.receive_freqs_.back() == io868::CH3);
  platform.advance(gfsk::SYNC_TIMEOUT_MAX_US + 100);  // the preamble was detected at 100 µs; the longest wait ends it
  EXPECT_EQ(chip1.receive_freqs_.back(), io868::CH3);
  EXPECT_EQ(core.state(1), RadioState::RX);
}

// === Events ===

TEST_F(KiteCoreTest, Events_ReachTheRadioTheyNameAndCarryItsIndex) {
  core.rx_on(1, io868::CH2, false);
  core.set_event_mask(::bridle::event_mask::RX_START);
  const uint8_t psdu[] = {1, 2, 3, 4};
  hal::RxFrame frame;
  frame.t_sync_us = 500;
  frame.freq_hz = CH20;
  frame.psdu = psdu;
  frame.len = sizeof(psdu);
  frame.fcs = ::bridle::FcsState::OK;
  chip1.events()->on_frame_start(1, 400, ieee802154::rx_end_deadline_us(400, 4), 4);
  chip1.events()->on_frame_end(1, frame);
  EXPECT_EQ(core.state(0), RadioState::IDLE);

  QueuedEvent event;
  ASSERT_TRUE(core.queue().pop(event));
  EXPECT_EQ(event.msg_type, static_cast<uint8_t>(MsgType::RX_START));
  ASSERT_TRUE(core.queue().pop(event));
  ASSERT_EQ(event.msg_type, static_cast<uint8_t>(MsgType::RX_FRAME));
  EXPECT_EQ(event.body[0], 1);  // radio index first in the body
}

TEST_F(KiteCoreTest, Events_TxDoneAndBusyReachTheTransmittingRadio) {
  core.tx(1, 5, make_tx(1));
  chip1.events()->on_tx_frame_done(1, 100, 900);
  EXPECT_EQ(core.state(1), RadioState::IDLE);
  EXPECT_EQ(core.stats().tx_ok, 1U);
  core.tx(0, 6, make_tx(0));
  chip0.events()->on_tx_busy(0, -40);
  EXPECT_EQ(core.stats().tx_err, 1U);
}

TEST_F(KiteCoreTest, Events_AbortsFaultsAndTheLevelReachTheRadioThatOwnsThem) {
  core.set_event_mask(::bridle::event_mask::RX_ABORT);
  core.rx_on(1, io868::CH2, false);
  chip1.rssi_dbm_ = -71;
  chip1.hold_rssi_ = true;
  core.request_rssi(1, 4);  // asked of the radio that listens, answered by its chip when it has a reading
  EXPECT_EQ(chip1.rssi_requests_, 1);
  EXPECT_EQ(chip0.rssi_requests_, 0);
  EXPECT_TRUE(core.reading_pending());
  chip1.events()->on_rssi(1, -71);
  EXPECT_FALSE(core.reading_pending());
  chip1.events()->on_frame_start(1, 100, ieee802154::rx_end_deadline_us(100, 16), 16);
  chip1.events()->on_rx_abort(1, 200, static_cast<uint8_t>(::bridle::RxAbortReason::BAD_PHR));
  EXPECT_EQ(core.stats().rx_abort, 1U);
  core.tx(0, 5, make_tx(0));
  chip0.events()->on_radio_fault(0, 3);
  EXPECT_EQ(core.state(0), RadioState::IDLE);
  EXPECT_EQ(core.state(1), RadioState::IDLE);  // the transmission had put it there
}

// === Boot and round trip ===

TEST_F(KiteCoreTest, Start_WritesReadyWithCounterZero) {
  core.start();
  core.poll();
  const auto messages = read_messages(link.from_core_);
  ASSERT_FALSE(messages.empty());
  EXPECT_EQ(messages[0].msg_type, static_cast<uint8_t>(MsgType::READY));
  EXPECT_EQ(messages[0].seq, 0);
}

TEST_F(KiteCoreTest, Poll_AnswersCommandsAndForwardsReceivedFramesInOrder) {
  core.start();
  core.poll();
  // set_params: phy_profile first, then sfd, then rx_on.
  link.inject(frame(static_cast<uint8_t>(MsgType::SET_PARAMS), 1,
                    {0, static_cast<uint8_t>(ParamId::PHY_PROFILE), 1,
                     static_cast<uint8_t>(::bridle::PhyProfile::IEEE802154_OQPSK_250K),
                     static_cast<uint8_t>(ParamId::SFD), 1, 0x56}));
  link.inject(frame(static_cast<uint8_t>(MsgType::RX_ON), 2, {0, 0x80, 0x08, 0x08, 0x92, 0}));  // channel 20
  core.poll();

  const uint8_t psdu[] = {9, 8, 7};
  hal::RxFrame rx;
  rx.t_sync_us = 700;
  rx.freq_hz = chip0.freq_hz_;
  rx.psdu = psdu;
  rx.len = sizeof(psdu);
  rx.fcs = ::bridle::FcsState::OK;
  chip0.events()->on_frame_start(0, 600, ieee802154::rx_end_deadline_us(600, 3), 3);
  chip0.events()->on_frame_end(0, rx);
  core.poll();

  const auto messages = read_messages(link.from_core_);
  std::vector<uint8_t> types;
  for (const Wire &w : messages)
    types.push_back(w.msg_type);
  EXPECT_EQ(types,
            (std::vector<uint8_t>{static_cast<uint8_t>(MsgType::READY), static_cast<uint8_t>(MsgType::PARAMS_ACK),
                                  static_cast<uint8_t>(MsgType::ACK), static_cast<uint8_t>(MsgType::RX_FRAME)}));
  EXPECT_EQ(core.state(0), RadioState::RX);
  for (size_t i = 0; i < messages.size(); i++)
    EXPECT_EQ(messages[i].seq, i);  // the message counter counts every message written
}

// === Reboot after the replies have left ===

/// A link that takes no byte for its open-settle time, as the USB port does after a host opens it.
class WithholdingLinkKiteCoreTest : public KiteCoreTest {
 public:
  static constexpr uint32_t WITHHOLD_MS = 300;  ///< The link's tx_withhold_max_ms(), as on USB.
  static_assert(WITHHOLD_MS - 1 > REBOOT_DRAIN_MAX_MS, "the tests need a withholding longer than the drain time");

  WithholdingLinkKiteCoreTest() {
    link.set_tx_withhold_max_ms(WITHHOLD_MS);
    link.set_write_budget(0);
    core.start();
    core.poll();
    // The host opens the port and at once sends hello, then soft_reset.
    link.inject(frame(static_cast<uint8_t>(MsgType::HELLO), 1));
    link.inject(frame(static_cast<uint8_t>(MsgType::SOFT_RESET), 2));
    core.poll();
  }

  /// Advances the clock by @p ms and runs one main-loop pass.
  void pass_after(uint32_t ms) {
    platform.uptime_ms_ += ms;
    core.poll();
  }
};

TEST_F(WithholdingLinkKiteCoreTest, SoftResetWaitsForALinkThatStillWithholdsBytesAndTheRepliesLeaveFirst) {
  pass_after(WITHHOLD_MS - 1);  // past REBOOT_DRAIN_MAX_MS alone, still inside the link's withholding
  EXPECT_EQ(platform.soft_resets_, 0);
  EXPECT_TRUE(link.from_core_.empty());
  link.unlimited();  // the link has settled and takes the staged bytes
  pass_after(1);
  std::vector<uint8_t> types;
  for (const Wire &w : read_messages(link.from_core_))
    types.push_back(w.msg_type);
  EXPECT_EQ(types, (std::vector<uint8_t>{static_cast<uint8_t>(MsgType::READY), static_cast<uint8_t>(MsgType::READY),
                                         static_cast<uint8_t>(MsgType::ACK)}))
      << "boot ready, the answer to hello, the ack of soft_reset";
  EXPECT_EQ(platform.soft_resets_, 1) << "the reboot follows the replies";
}

TEST_F(WithholdingLinkKiteCoreTest, SoftResetStillHappensWhenTheLinkNeverAcceptsAByte) {
  pass_after(reboot_drain_bound_ms(WITHHOLD_MS) - 1);
  EXPECT_EQ(platform.soft_resets_, 0);
  pass_after(2);
  EXPECT_EQ(platform.soft_resets_, 1);
  EXPECT_TRUE(link.from_core_.empty());
}

TEST_F(KiteCoreTest, SoftResetWithALinkThatTakesBytesAtOnceRebootsInThatPass) {
  core.start();
  core.poll();
  link.inject(frame(static_cast<uint8_t>(MsgType::SOFT_RESET), 2));
  core.poll();
  EXPECT_EQ(platform.soft_resets_, 1);
  const auto messages = read_messages(link.from_core_);
  ASSERT_EQ(messages.size(), 2U);
  EXPECT_EQ(messages[1].msg_type, static_cast<uint8_t>(MsgType::ACK));
}

}  // namespace
