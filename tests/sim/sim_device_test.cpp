/// @file sim_device_test.cpp
/// @brief `sim/sim_device.h`: the core on the simulated world: the boot `ready` on both links and its
/// two radios, a
/// soft reset and a bootloader request carried out, what survives a reset and what does not, and
/// the clock stopping on output.
/// @ingroup kite_tests

#include "sim/sim_device.h"

#include "core/codec/messages.h"
#include "core/dispatcher.h"
#include "models/sx1262_gfsk.h"
#include "support/vectors.h"
#include "support/wire.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::sim;
using namespace kite::test;
using ::bridle::MsgType;

/// Every message the device wrote on @p link since the last call.
std::vector<Wire> written(SimDevice &device, size_t link) {
  std::vector<uint8_t> stream;
  for (const auto &chunk : device.link(link).take_output())
    stream.insert(stream.end(), chunk.bytes.begin(), chunk.bytes.end());
  return read_messages(stream);
}

/// Puts a command on @p link and lets the core take it in.
void command(SimDevice &device, size_t link, MsgType type, uint8_t seq, const std::vector<uint8_t> &body = {}) {
  device.link(link).inject(frame(static_cast<uint8_t>(type), seq, body));
  device.poll();
}

TEST(SimDevice, BootsWithAReadyOnBothLinksWithEventCounterZero) {
  SimDevice device;
  for (size_t link = 0; link < SimDevice::LINKS; link++) {
    const auto messages = written(device, link);
    ASSERT_EQ(messages.size(), 1U) << link;
    EXPECT_EQ(messages[0].msg_type, static_cast<uint8_t>(MsgType::READY));
    EXPECT_EQ(messages[0].seq, 0);
  }
}

/// The `enter_loader` magic (spec §3.3).
const std::vector<uint8_t> ENTER_LOADER_MAGIC = {0x4C, 0x44, 0x52, 0x31};

TEST(SimDevice, EachLinkStatesWhetherTheLoaderServesIt) {
  SimDevice device;  // the board's: the loader serves the UART, not the USB port
  EXPECT_EQ(ready_info(written(device, 0).at(0), ::bridle::InfoId::LOADER_LINK), (std::vector<uint8_t>{1}));
  EXPECT_EQ(ready_info(written(device, 1).at(0), ::bridle::InfoId::LOADER_LINK), (std::vector<uint8_t>{0}));
  command(device, 0, MsgType::HELLO, 1);  // the host link's ready describes the host link
  EXPECT_EQ(ready_info(written(device, 0).at(0), ::bridle::InfoId::LOADER_LINK), (std::vector<uint8_t>{1}));
}

TEST(SimDevice, ALoaderThatServesNoLinkIsStatedOnBothLinks) {
  SimDevice device(false);
  for (size_t link = 0; link < SimDevice::LINKS; link++)
    EXPECT_EQ(ready_info(written(device, link).at(0), ::bridle::InfoId::LOADER_LINK), (std::vector<uint8_t>{0}));
}

TEST(SimDevice, EnterLoaderOverTheUsbPortIsRefusedAndTheBoardStaysInTheApplication) {
  SimDevice device;
  written(device, 1);
  const uint32_t boots = device.boots();
  command(device, 1, MsgType::ENTER_LOADER, 4, ENTER_LOADER_MAGIC);
  const auto messages = written(device, 1);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].msg_type, static_cast<uint8_t>(MsgType::ERROR));
  EXPECT_EQ(messages[0].body[1], static_cast<uint8_t>(::bridle::ErrorCode::UNSUPPORTED));
  device.clock().advance(1'000'000);
  device.poll();
  EXPECT_EQ(device.boots(), boots) << "nothing rebooted";
  EXPECT_FALSE(device.in_loader());
  EXPECT_NE(device.core(), nullptr);
}

TEST(SimDevice, EnterLoaderOverTheUartEntersTheLoaderWhereItIsServed) {
  SimDevice device;
  written(device, 0);
  command(device, 0, MsgType::ENTER_LOADER, 4, ENTER_LOADER_MAGIC);
  device.clock().advance(1'000'000);
  device.poll();
  EXPECT_TRUE(device.in_loader());
}

TEST(SimDevice, EnterLoaderOverTheUartIsRefusedWhenTheLoaderServesNoLink) {
  SimDevice device(false);
  written(device, 0);
  command(device, 0, MsgType::ENTER_LOADER, 4, ENTER_LOADER_MAGIC);
  device.clock().advance(1'000'000);
  device.poll();
  EXPECT_FALSE(device.in_loader());
  const auto messages = written(device, 0);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].body[1], static_cast<uint8_t>(::bridle::ErrorCode::UNSUPPORTED));
}

TEST(SimDevice, AnsweringACommandNeedsNoMoreThanAPoll) {
  SimDevice device;
  written(device, 0);
  command(device, 0, MsgType::HELLO, 5);
  const auto messages = written(device, 0);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].body[0], 5);  // cmd_seq
}

TEST(SimDevice, ASoftResetRestartsTheCoreAndItsEventCounter) {
  SimDevice device;
  command(device, 0, MsgType::HELLO, 1);
  written(device, 0);
  command(device, 0, MsgType::SOFT_RESET, 2);
  const auto messages = written(device, 0);
  ASSERT_EQ(messages.size(), 2U);
  EXPECT_EQ(messages[0].msg_type, static_cast<uint8_t>(MsgType::ACK));  // the soft_reset is answered first
  EXPECT_EQ(messages[0].body[0], 2);
  EXPECT_EQ(messages[1].msg_type, static_cast<uint8_t>(MsgType::READY));
  EXPECT_EQ(messages[1].seq, 0);
  EXPECT_EQ(messages[1].body[0], 0);  // the unsolicited boot ready
  EXPECT_EQ(ready_info(messages[1], ::bridle::InfoId::RESET_CAUSE), (std::vector<uint8_t>{0x03}));  // `soft`
}

TEST(SimDevice, ASoftResetWaitsForTheTransmitterToSendTheAck) {
  SimDevice device;
  written(device, 0);
  device.link(0).set_tx_time_us(50'000);  // the DMA transfer of the ack takes 50 ms to leave
  const uint32_t boots = device.boots();
  command(device, 0, MsgType::SOFT_RESET, 2);
  EXPECT_EQ(device.boots(), boots) << "the ack is still in the transmitter";
  device.clock().advance(49'000);
  device.poll();
  EXPECT_EQ(device.boots(), boots);
  device.clock().advance(2'000);
  device.poll();
  EXPECT_EQ(device.boots(), boots + 1);
}

TEST(SimDevice, ASoftResetHappensAfterTheDrainBoundEvenIfTheTransmitterNeverFinishes) {
  SimDevice device;
  written(device, 0);
  device.link(0).set_tx_time_us(10'000'000);
  const uint32_t boots = device.boots();
  command(device, 0, MsgType::SOFT_RESET, 2);
  device.clock().advance(static_cast<uint64_t>(kite::core::REBOOT_DRAIN_MAX_MS - 1) * 1000);
  device.poll();
  EXPECT_EQ(device.boots(), boots);
  device.clock().advance(2'000);
  device.poll();
  EXPECT_EQ(device.boots(), boots + 1);
}

TEST(SimDevice, AResetReleasesTheHostLinkBinding) {
  SimDevice device;
  command(device, 0, MsgType::HELLO, 1);  // link 0 is the host link
  command(device, 1, MsgType::HELLO, 1);  // and link 1 is told so
  written(device, 0);
  const auto refused = written(device, 1);
  ASSERT_GE(refused.size(), 1U);
  EXPECT_EQ(refused.back().msg_type, static_cast<uint8_t>(MsgType::ERROR));
  command(device, 0, MsgType::SOFT_RESET, 2);
  written(device, 0);
  written(device, 1);
  command(device, 1, MsgType::HELLO, 3);  // now link 1 speaks first
  const auto answered = written(device, 1);
  ASSERT_EQ(answered.size(), 1U);
  EXPECT_EQ(answered[0].msg_type, static_cast<uint8_t>(MsgType::READY));
}

TEST(SimDevice, ThePinResetBootsWithCausePin) {
  SimDevice device;
  written(device, 0);
  device.reset_pin();
  const auto messages = written(device, 0);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(ready_info(messages[0], ::bridle::InfoId::RESET_CAUSE), (std::vector<uint8_t>{0x01}));  // `pin`
}

TEST(SimDevice, TheBootloaderSpeaksNoBridleUntilTheNextReset) {
  SimDevice device;
  written(device, 0);
  // enter_bootloader with its magic (spec §3.1): ad 10 07 b0.
  command(device, 0, MsgType::ENTER_BOOTLOADER, 1, {0xAD, 0x10, 0x07, 0xB0});
  EXPECT_TRUE(device.in_bootloader());
  EXPECT_EQ(device.core(), nullptr);
  const auto before = written(device, 0);  // the ack of enter_bootloader left before the reboot
  ASSERT_EQ(before.size(), 1U);
  EXPECT_EQ(before[0].msg_type, static_cast<uint8_t>(MsgType::ACK));
  command(device, 0, MsgType::HELLO, 2);
  EXPECT_TRUE(written(device, 0).empty());
  device.reset_pin();
  EXPECT_FALSE(device.in_bootloader());
  EXPECT_EQ(written(device, 0).size(), 1U);
}

TEST(SimDevice, FramesOnTheAirWhileTheDeviceSitsInItsBootloaderReachNoCore) {
  SimDevice device;
  command(device, 0, MsgType::HELLO, 1);
  command(device, 0, MsgType::SET_PARAMS, 2, {0, 0x04, 1, 0, 0x01, 1, 0x56});
  command(device, 0, MsgType::RX_ON, 3, {0, 0x40, 0x90, 0x8A, 0x90, 0});
  const uint64_t start = device.clock().now_us() + 500;
  device.air().add_frame(SimAir::peer_frame(2425000000U, start, {1, 2, 3}));
  command(device, 0, MsgType::ENTER_BOOTLOADER, 5, {0xAD, 0x10, 0x07, 0xB0});  // the frame is still to come
  ASSERT_TRUE(device.in_bootloader());
  device.clock().advance_to(start + 10000);  // its sync and end reach a radio that has no core to tell
  EXPECT_TRUE(device.in_bootloader());
}

TEST(SimDevice, TheClockAndTheAirSurviveAResetButTheRadioDoesNotListenAfterIt) {
  SimDevice device;
  device.clock().advance_to(5000);
  device.air().add_frame(SimAir::peer_frame(2425000000U, 6000, {1, 2, 3}));
  device.reset_pin();
  EXPECT_EQ(device.clock().now_us(), 5000U);  // simulated time goes on
  written(device, 0);
  device.clock().advance_to(10000);
  EXPECT_TRUE(written(device, 0).empty());  // nothing listens: rx_on is a command the host has not sent
}

TEST(SimDevice, AnEventAfterEveryClockEventRunsTheMainLoop) {
  SimDevice device;
  command(device, 0, MsgType::HELLO, 1);
  written(device, 0);
  // configure and listen on channel 15, then a frame: the rx_frame is written when the frame ends.
  command(device, 0, MsgType::SET_PARAMS, 2, {0, 0x04, 1, 0, 0x01, 1, 0x56});
  command(device, 0, MsgType::RX_ON, 3, {0, 0x40, 0x90, 0x8A, 0x90, 0});
  written(device, 0);
  const uint64_t start = device.clock().now_us() + 1000;
  device.air().add_frame(SimAir::peer_frame(2425000000U, start, {1, 2, 3}));
  device.clock().advance_to(start + 10000);
  const auto messages = written(device, 0);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].msg_type, static_cast<uint8_t>(MsgType::RX_FRAME));
}

TEST(SimDevice, StopOnOutputEndsTheAdvanceAtTheFirstWrite) {
  SimDevice device;
  command(device, 0, MsgType::HELLO, 1);
  written(device, 0);
  written(device, 1);  // the boot ready waiting on the other link counts as output too
  command(device, 0, MsgType::SET_PARAMS, 2, {0, 0x04, 1, 0, 0x01, 1, 0x56});
  command(device, 0, MsgType::RX_ON, 3, {0, 0x40, 0x90, 0x8A, 0x90, 0});
  written(device, 0);
  const uint64_t start = device.clock().now_us() + 1000;
  device.air().add_frame(SimAir::peer_frame(2425000000U, start, {1, 2, 3}));
  device.stop_on_output(true);
  device.clock().advance_to(start + 100000);
  EXPECT_EQ(device.clock().now_us(), start + 160 + (1 + 5) * 32);  // the frame's last bit
  EXPECT_EQ(written(device, 0).size(), 1U);
}

// === The dual-band board ===

/// The `radio` descriptors of a `ready` body, by radio index.
std::vector<kite::codec::RadioDescriptor> radios_of(const kite::codec::Ready &ready) {
  std::vector<kite::codec::RadioDescriptor> out;
  size_t offset = 0;
  kite::codec::Tlv tlv;
  while (ready.info.next(offset, tlv)) {
    kite::codec::RadioDescriptor radio;
    if (tlv.id == static_cast<uint8_t>(::bridle::InfoId::RADIO) && kite::codec::decode(tlv.value, tlv.len, radio))
      out.push_back(radio);
  }
  return out;
}

TEST(SimDevice, TheBootReadyListsTheTwoRadiosOfTheSpecsDualBandVector) {
  SimDevice device;
  const auto messages = written(device, 0);
  ASSERT_EQ(messages.size(), 1U);
  kite::codec::Ready ready;
  ASSERT_TRUE(decode_body(messages[0], ready));
  const auto &vector = kite::test::vector_named("ready_dual_band");
  std::vector<uint8_t> vector_body(vector.decoded + 2, vector.decoded + vector.decoded_len - 2);
  kite::codec::Ready expected;
  ASSERT_TRUE(kite::codec::decode(vector_body.data(), vector_body.size(), expected));
  EXPECT_EQ(ready.mcu, expected.mcu);  // the MCU's chip id
  EXPECT_EQ(ready.caps & ::bridle::device_caps::CONCURRENT_RADIOS, 0U);
  const auto radios = radios_of(ready);
  const auto expected_radios = radios_of(expected);
  ASSERT_EQ(radios.size(), expected_radios.size());
  for (size_t i = 0; i < radios.size(); i++) {
    EXPECT_EQ(radios[i].radio, i);
    EXPECT_EQ(radios[i].profiles, expected_radios[i].profiles) << "radio " << i;
  }
  // The vector's gfsk_raw radio is the SX1262 model's, value for value.
  EXPECT_EQ(radios[1].band_min_hz, expected_radios[1].band_min_hz);
  EXPECT_EQ(radios[1].band_max_hz, expected_radios[1].band_max_hz);
  EXPECT_EQ(radios[1].tx_power_min_dbm, expected_radios[1].tx_power_min_dbm);
  EXPECT_EQ(radios[1].tx_power_max_dbm, expected_radios[1].tx_power_max_dbm);
  EXPECT_EQ(radios[1].max_payload_bytes, expected_radios[1].max_payload_bytes);
  EXPECT_EQ(radios[1].caps, expected_radios[1].caps);
}

TEST(SimDevice, TheGfskRawRadioAdvertisesTheSx1262ModelAndTheOtherTheNrf52840) {
  SimDevice device;
  const auto messages = written(device, 0);
  kite::codec::Ready ready;
  ASSERT_TRUE(decode_body(messages[0], ready));
  const auto radios = radios_of(ready);
  ASSERT_EQ(radios.size(), 2U);
  EXPECT_EQ(radios[0].profiles, ::bridle::phy_profiles::IEEE802154_OQPSK_250K);
  EXPECT_EQ(radios[1].profiles, ::bridle::phy_profiles::GFSK_RAW);
  const kite::hal::RadioInfo gfsk = kite::models::sx1262::radio_info();
  EXPECT_EQ(radios[1].caps, gfsk.caps);
  EXPECT_EQ(radios[1].band_min_hz, gfsk.band_min_hz);
  EXPECT_EQ(radios[1].max_payload_bytes, gfsk.max_payload_bytes);
}

TEST(SimDevice, TheIo868SetupIsAnsweredWithTheSpecsAckByteForByte) {
  SimDevice device;
  written(device, 0);
  command(device, 0, MsgType::SET_PARAMS, 4, kite::test::vector_body("set_params_io868"));
  const auto messages = written(device, 0);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].msg_type, static_cast<uint8_t>(MsgType::PARAMS_ACK));
  EXPECT_EQ(messages[0].body, kite::test::vector_body("params_ack_io868"));
}

TEST(SimDevice, AResetLeavesBothRadiosUnconfigured) {
  SimDevice device;
  written(device, 0);
  command(device, 0, MsgType::SET_PARAMS, 1, {1, 0x04, 1, 1});  // radio 1 to gfsk_raw
  written(device, 0);
  command(device, 0, MsgType::SOFT_RESET, 2);
  written(device, 0);
  command(device, 0, MsgType::RX_ON, 3, {1, 0xF0, 0x1F, 0xCB, 0x33, 0});  // 868.95 MHz
  const auto messages = written(device, 0);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].msg_type, static_cast<uint8_t>(MsgType::ERROR));
  EXPECT_EQ(messages[0].body[1], static_cast<uint8_t>(::bridle::ErrorCode::NOT_CONFIGURED));
}

// === Host link release, expiry and takeover (spec §2.1) ===

/// The `reset_cause` of a `ready` message.
uint8_t cause_of(const Wire &ready) { return ready_info(ready, ::bridle::InfoId::RESET_CAUSE).at(0); }

/// Makes link @p link the host link, configures radio 0 for 802.15.4 and starts the wake-up strobe (about
/// 0.5 s on the air). Returns once the strobe has begun.
void start_strobe(SimDevice &device, size_t link) {
  command(device, link, MsgType::HELLO, 1);
  command(device, link, MsgType::SET_PARAMS, 2, {0, 0x04, 1, 0, 0x01, 1, 0x56});
  command(device, link, MsgType::TX, 3, kite::test::vector_body("tx_io2g4_wake_strobe"));
  device.clock().advance(100'000);
  device.poll();
}

TEST(SimDeviceLinkClaim, ClosingTheHostUsbPortStopsTheTransmissionAtOnceAndNothingIsEverReportedForIt) {
  SimDevice device;
  start_strobe(device, 1);
  const size_t on_air = device.air().device_frames().size();
  ASSERT_GT(on_air, 10U);
  ASSERT_LT(on_air, 400U) << "the strobe must still be running";
  written(device, 0);
  written(device, 1);
  device.link(1).close_port();
  device.poll();
  device.clock().advance(2'000'000);
  device.poll();
  EXPECT_LE(device.air().device_frames().size(), on_air + 1) << "no frame after the close";
  for (size_t link = 0; link < SimDevice::LINKS; link++) {
    for (const auto &m : written(device, link))
      EXPECT_NE(m.msg_type, static_cast<uint8_t>(MsgType::TX_DONE)) << "link " << link;
  }
}

TEST(SimDeviceLinkClaim, AfterTheCloseOnlyAHelloOnTheUartTakesTheBoardAndItFindsItUnconfigured) {
  SimDevice device;
  start_strobe(device, 1);
  device.link(1).close_port();
  device.poll();
  written(device, 0);
  command(device, 0, MsgType::GET_STATS, 5, {0});
  auto refused = written(device, 0);
  ASSERT_EQ(refused.size(), 1U);
  EXPECT_EQ(refused[0].msg_type, static_cast<uint8_t>(MsgType::ERROR));
  command(device, 0, MsgType::HELLO, 6);
  const auto ready = written(device, 0);
  ASSERT_EQ(ready.size(), 1U);
  EXPECT_EQ(ready[0].msg_type, static_cast<uint8_t>(MsgType::READY));
  EXPECT_EQ(ready[0].seq, 0);
  EXPECT_EQ(cause_of(ready[0]), static_cast<uint8_t>(::bridle::ResetCause::LINK_TAKEOVER));
  command(device, 0, MsgType::RX_ON, 7, {0, 0x40, 0x90, 0x8A, 0x90, 0});
  const auto not_configured = written(device, 0);
  ASSERT_EQ(not_configured.size(), 1U);
  EXPECT_EQ(not_configured[0].msg_type, static_cast<uint8_t>(MsgType::ERROR));
  EXPECT_EQ(not_configured[0].body[1], static_cast<uint8_t>(::bridle::ErrorCode::NOT_CONFIGURED));
}

TEST(SimDeviceLinkClaim, SixtySecondsOfSilenceLetAHelloOnTheOtherLinkTakeOver) {
  SimDevice device;
  command(device, 0, MsgType::HELLO, 1);
  command(device, 0, MsgType::SET_PARAMS, 2, {0, 0x04, 1, 0, 0x01, 1, 0x56});
  command(device, 0, MsgType::SET_PARAMS, 3, {0xFF, static_cast<uint8_t>(::bridle::ParamId::EVENT_MASK), 1, 1});
  device.core()->stats().link_err = 7;
  written(device, 0);
  written(device, 1);
  device.clock().advance(59'000'000);
  device.poll();
  command(device, 1, MsgType::HELLO, 4);
  EXPECT_EQ(written(device, 1).back().msg_type, static_cast<uint8_t>(MsgType::ERROR)) << "59 s: still the host's";
  device.clock().advance(1'000'000);
  device.poll();
  command(device, 1, MsgType::GET_STATS, 5, {0});
  EXPECT_EQ(written(device, 1).back().msg_type, static_cast<uint8_t>(MsgType::ERROR)) << "only a hello takes it";
  command(device, 1, MsgType::HELLO, 6);
  const auto ready = written(device, 1);
  ASSERT_EQ(ready.size(), 1U);
  EXPECT_EQ(ready[0].msg_type, static_cast<uint8_t>(MsgType::READY));
  EXPECT_EQ(ready[0].seq, 0) << "the new link's counter restarts";
  EXPECT_EQ(ready[0].body[0], 6);
  EXPECT_EQ(cause_of(ready[0]), static_cast<uint8_t>(::bridle::ResetCause::LINK_TAKEOVER));
  EXPECT_EQ(device.core()->event_mask(), 0) << "event_mask is back at its boot value";
  EXPECT_EQ(device.core()->state(0), kite::core::RadioState::UNCONFIGURED);
  EXPECT_EQ(device.core()->stats().link_err, 7U) << "the counters count since boot";
  command(device, 0, MsgType::GET_STATS, 7, {0});
  const auto old = written(device, 0);
  ASSERT_FALSE(old.empty());
  EXPECT_EQ(old.back().msg_type, static_cast<uint8_t>(MsgType::ERROR)) << "the old link is an ordinary other link";
}

TEST(SimDeviceLinkClaim, ASilentHostLinkKeepsWorkingWhileTheOtherLinkSaysNothing) {
  SimDevice device;
  command(device, 0, MsgType::HELLO, 1);
  written(device, 0);
  device.clock().advance(200'000'000);
  device.poll();
  command(device, 0, MsgType::HELLO, 2);
  const auto answered = written(device, 0);
  ASSERT_EQ(answered.size(), 1U);
  EXPECT_EQ(answered[0].msg_type, static_cast<uint8_t>(MsgType::READY));
  EXPECT_NE(cause_of(answered[0]), static_cast<uint8_t>(::bridle::ResetCause::LINK_TAKEOVER));
}

TEST(SimDeviceLinkClaim, TheReopenedUsbPortAfterAReleaseIsNotOfferedTheBootReady) {
  SimDevice device;
  command(device, 1, MsgType::HELLO, 1);
  device.link(1).close_port();
  device.poll();
  written(device, 1);
  device.link(1).open_port();
  device.poll();
  EXPECT_TRUE(written(device, 1).empty());
  command(device, 1, MsgType::HELLO, 2);
  const auto ready = written(device, 1);
  ASSERT_EQ(ready.size(), 1U);
  EXPECT_EQ(ready[0].seq, 0);
}

TEST(SimDeviceLinkClaim, BeforeAnyHostLinkIsChosenAReopenedUsbPortGetsTheBootReadyAgain) {
  SimDevice device;
  written(device, 1);
  device.link(1).close_port();
  device.poll();
  device.link(1).open_port();
  device.poll();
  const auto messages = written(device, 1);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].msg_type, static_cast<uint8_t>(MsgType::READY));
  EXPECT_EQ(messages[0].seq, 0);
}

}  // namespace
