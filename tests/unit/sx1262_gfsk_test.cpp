/// @file sx1262_gfsk_test.cpp
/// @brief `models/sx1262_gfsk.h`: the register encodings of the modem params against the values
/// known from the chip's datasheet and from hardware, the receiver bandwidth grid, the packet-params
/// block (the preamble is counted in bits), the advertised descriptor and the frame size limit.
/// @ingroup kite_tests

#include "models/sx1262_gfsk.h"

#include "core/codec/messages.h"
#include "core/event_queue.h"
#include "support/io868.h"

#include <gtest/gtest.h>

#include <vector>

namespace {

using namespace kite::models::sx1262;
namespace hal = kite::hal;
namespace io868 = kite::test::io868;

// === Registers ===

TEST(Sx1262Registers, TheBitRateAndTheDeviationOfIo868AreTheValuesProvenOnHardware) {
  EXPECT_EQ(bitrate_register(38400), 0x00682BU);
  EXPECT_EQ(fdev_register(19200), 0x004EA5U);
}

TEST(Sx1262Registers, TheFrequencyRegisterOfTheThreeIo868ChannelsIsComputedIn64Bits) {
  EXPECT_EQ(frequency_register(868950000), 0x364F3333U);
  EXPECT_EQ(frequency_register(868250000), 0x36440000U);  // 868.25 MHz
  EXPECT_EQ(frequency_register(869850000), 0x365D999AU);  // 869.85 MHz, rounded to the nearest step
  EXPECT_EQ(frequency_register(870000000), 0x36600000U);
}

TEST(Sx1262Registers, PulseShapesMapToTheDatasheetBytes) {
  const std::pair<bridle::PulseShape, uint8_t> table[] = {{bridle::PulseShape::NONE, 0x00},
                                                          {bridle::PulseShape::GAUSSIAN_BT_0_3, 0x08},
                                                          {bridle::PulseShape::GAUSSIAN_BT_0_5, 0x09},
                                                          {bridle::PulseShape::GAUSSIAN_BT_0_7, 0x0A},
                                                          {bridle::PulseShape::GAUSSIAN_BT_1_0, 0x0B}};
  for (const auto &[shape, reg] : table) {
    uint8_t out = 0xFF;
    ASSERT_TRUE(pulse_shape_register(static_cast<uint8_t>(shape), out));
    EXPECT_EQ(out, reg);
  }
  uint8_t out = 0;
  EXPECT_FALSE(pulse_shape_register(5, out));
}

TEST(Sx1262Registers, ModulationParamsOfIo868AreTheBytesOfTheDatasheetExample) {
  uint8_t out[MODULATION_PARAMS_BYTES];
  ASSERT_TRUE(modulation_params(io868::modem(), out));
  // bit rate 0x00682B, Gaussian BT 1.0 (0x0B), 117.3 kHz (0x0B), deviation 0x004EA5
  EXPECT_EQ((std::vector<uint8_t>(out, out + 8)),
            (std::vector<uint8_t>{0x00, 0x68, 0x2B, 0x0B, 0x0B, 0x00, 0x4E, 0xA5}));
}

TEST(Sx1262Registers, ModulationParamsRefuseValuesTheChipHasNoRegisterFor) {
  uint8_t out[MODULATION_PARAMS_BYTES];
  hal::GfskConfig config = io868::modem();
  config.bitrate_bps = 599;
  EXPECT_FALSE(modulation_params(config, out));
  config = io868::modem();
  config.fdev_hz = 0;  // not set yet
  EXPECT_FALSE(modulation_params(config, out));
  config = io868::modem();
  config.rx_bw_hz = 100000;  // not a step: apply_gfsk() rounds it first
  EXPECT_FALSE(modulation_params(config, out));
}

// === Receiver bandwidth ===

TEST(Sx1262Bandwidth, ARequestOnAStepIsAppliedAsIs) {
  BandwidthStep step{};
  ASSERT_TRUE(rx_bandwidth_step(117300, step));
  EXPECT_EQ(step.hz, 117300U);
  EXPECT_EQ(step.reg, 0x0B);
  ASSERT_TRUE(rx_bandwidth_step(58600, step));
  EXPECT_EQ(step.hz, 58600U);
  EXPECT_EQ(step.reg, 0x0C);
}

TEST(Sx1262Bandwidth, ARequestBetweenStepsGetsTheNextOneUpNeverBelow) {
  BandwidthStep step{};
  ASSERT_TRUE(rx_bandwidth_step(76800, step));  // what 38.4 kb/s + 2 × 19.2 kHz needs
  EXPECT_EQ(step.hz, 78200U);
  EXPECT_EQ(step.reg, 0x1B);
  ASSERT_TRUE(rx_bandwidth_step(58601, step));
  EXPECT_EQ(step.hz, 78200U);
  ASSERT_TRUE(rx_bandwidth_step(1, step));
  EXPECT_EQ(step.hz, 4800U);
}

TEST(Sx1262Bandwidth, TheWidestStepIsTheLimit) {
  BandwidthStep step{};
  ASSERT_TRUE(rx_bandwidth_step(467000, step));
  EXPECT_EQ(step.reg, 0x09);
  EXPECT_FALSE(rx_bandwidth_step(467001, step));
}

TEST(Sx1262Bandwidth, TheStepsOfTheHostsFieldProvenOptionsHaveTheirRegisterBytes) {
  const std::pair<uint32_t, uint8_t> proven[] = {{39000, 0x1C},  {46900, 0x14},  {58600, 0x0C}, {78200, 0x1B},
                                                 {117300, 0x0B}, {156200, 0x1A}, {187200, 0x12}};
  for (const auto &[hz, reg] : proven) {
    BandwidthStep step{};
    ASSERT_TRUE(rx_bandwidth_step(hz, step)) << hz;
    EXPECT_EQ(step.hz, hz);
    EXPECT_EQ(step.reg, reg) << hz;
  }
}

// === apply_gfsk ===

TEST(Sx1262Apply, TheBandwidthIsRoundedUpAndEverythingElseIsKept) {
  hal::GfskConfig wanted = io868::modem();
  wanted.rx_bw_hz = 76800;
  hal::GfskConfig applied;
  ASSERT_TRUE(apply_gfsk(wanted, applied));
  EXPECT_EQ(applied.rx_bw_hz, 78200U);
  EXPECT_EQ(applied.bitrate_bps, 38400U);
  EXPECT_EQ(applied.sync_len, 3);
  EXPECT_EQ(applied.sync_word[2], 0x99);
}

TEST(Sx1262Apply, AnIncompleteSetPassesAndAZeroBandwidthTakesTheDefault) {
  hal::GfskConfig applied;
  ASSERT_TRUE(apply_gfsk(hal::GfskConfig{}, applied));  // nothing set yet
  EXPECT_EQ(applied.bitrate_bps, 0U);
  EXPECT_EQ(applied.rx_bw_hz, DEFAULT_RX_BW_HZ);
}

TEST(Sx1262Apply, ValuesBeyondTheChipsRangeAreRefused) {
  hal::GfskConfig applied;
  hal::GfskConfig wanted = io868::modem();
  wanted.bitrate_bps = BITRATE_MAX_BPS + 1;
  EXPECT_FALSE(apply_gfsk(wanted, applied));
  wanted = io868::modem();
  wanted.bitrate_bps = BITRATE_MIN_BPS - 1;
  EXPECT_FALSE(apply_gfsk(wanted, applied));
  wanted = io868::modem();
  wanted.fdev_hz = FDEV_MAX_HZ + 1;
  EXPECT_FALSE(apply_gfsk(wanted, applied));
  wanted = io868::modem();
  wanted.rx_bw_hz = 500000;
  EXPECT_FALSE(apply_gfsk(wanted, applied));
  wanted = io868::modem();
  wanted.pulse_shape = 5;
  EXPECT_FALSE(apply_gfsk(wanted, applied));
}

TEST(Sx1262Apply, ALimitItselfIsAccepted) {
  hal::GfskConfig applied;
  hal::GfskConfig wanted = io868::modem();
  wanted.bitrate_bps = BITRATE_MAX_BPS;
  wanted.fdev_hz = FDEV_MAX_HZ;
  wanted.rx_bw_hz = 467000;
  EXPECT_TRUE(apply_gfsk(wanted, applied));
  wanted.bitrate_bps = BITRATE_MIN_BPS;
  EXPECT_TRUE(apply_gfsk(wanted, applied));
}

// === Packet params ===

TEST(Sx1262Packet, ThePreambleIsCountedInBitsNotBytes) {
  EXPECT_EQ(preamble_bits(8), 64);
  EXPECT_EQ(preamble_bits(1024), 8192);
  EXPECT_EQ(preamble_bits(MAX_PREAMBLE_BYTES), 65528);
}

TEST(Sx1262Packet, PacketParamsOfAnEightByteAndAThousandByteWakeUp) {
  uint8_t out[PACKET_PARAMS_BYTES];
  ASSERT_TRUE(packet_params(io868::modem(), 8, 16, out));
  // 64 preamble bits, 8-bit detector (0x04), 24 sync bits, no address filter, fixed length, 16 bytes, CRC off, no
  // whitening
  EXPECT_EQ((std::vector<uint8_t>(out, out + 9)),
            (std::vector<uint8_t>{0x00, 0x40, 0x04, 0x18, 0x00, 0x00, 16, 0x01, 0x00}));
  ASSERT_TRUE(packet_params(io868::modem(), 1024, 16, out));
  EXPECT_EQ((std::vector<uint8_t>(out, out + 9)),
            (std::vector<uint8_t>{0x20, 0x00, 0x04, 0x18, 0x00, 0x00, 16, 0x01, 0x00}));
}

TEST(Sx1262Packet, TheLongestPreambleFitsAndOneMoreByteDoesNot) {
  uint8_t out[PACKET_PARAMS_BYTES];
  EXPECT_TRUE(packet_params(io868::modem(), MAX_PREAMBLE_BYTES, 1, out));
  EXPECT_EQ(out[0], 0xFF);
  EXPECT_EQ(out[1], 0xF8);
  EXPECT_FALSE(packet_params(io868::modem(), MAX_PREAMBLE_BYTES + 1, 1, out));
}

TEST(Sx1262Packet, ThePreambleDetectorLengthsMapToConsecutiveBytes) {
  const std::pair<uint8_t, uint8_t> table[] = {{8, 0x04}, {16, 0x05}, {24, 0x06}, {32, 0x07}};
  for (const auto &[bits, reg] : table) {
    uint8_t out = 0;
    ASSERT_TRUE(preamble_detect_register(bits, out)) << int(bits);
    EXPECT_EQ(out, reg);
  }
  uint8_t out = 0;
  for (uint8_t bits : {0, 4, 12, 40})
    EXPECT_FALSE(preamble_detect_register(bits, out)) << int(bits);
}

TEST(Sx1262Packet, ASyncWordIsCountedInBits) {
  hal::GfskConfig config = io868::modem();
  config.sync_len = 8;
  uint8_t out[PACKET_PARAMS_BYTES];
  ASSERT_TRUE(packet_params(config, 8, 1, out));
  EXPECT_EQ(out[3], 64);
}

// === TX power and timing ===

TEST(Sx1262Power, TheRequestIsClampedToTheChipsRange) {
  EXPECT_EQ(apply_tx_power(14), 14);
  EXPECT_EQ(apply_tx_power(-40), -9);
  EXPECT_EQ(apply_tx_power(127), 22);
  EXPECT_EQ(apply_tx_power(22), 22);
  EXPECT_EQ(apply_tx_power(-9), -9);
}

TEST(Sx1262Timing, TheDetectorNeedsItsBitTimes) {
  EXPECT_EQ(preamble_detect_us(8, 38400), 208U);
  EXPECT_EQ(preamble_detect_us(32, 38400), 833U);
  EXPECT_EQ(preamble_detect_us(8, 0), 0U);
}

// === The descriptor ===

TEST(Sx1262Info, TheDescriptorIsAGfskRawRadioOfTheEuBand) {
  const hal::RadioInfo info = radio_info();
  EXPECT_EQ(info.profiles, bridle::phy_profiles::GFSK_RAW);
  EXPECT_EQ(info.band_min_hz, 863000000U);
  EXPECT_EQ(info.band_max_hz, 870000000U);
  EXPECT_EQ(info.tx_power_min_dbm, -9);
  EXPECT_EQ(info.tx_power_max_dbm, 22);
  EXPECT_EQ(info.max_preamble_bytes, 8191);
  EXPECT_EQ(info.ramp_up_us, RAMP_UP_US);
}

TEST(Sx1262Info, TheCapabilitiesAreExactlyThoseOfTheChip) {
  using namespace bridle::radio_caps;
  const uint32_t expected = RX_SCAN | CCA;
  EXPECT_EQ(radio_info().caps, expected);
  for (uint32_t missing : {STROBE, AT_TIME})
    EXPECT_EQ(radio_info().caps & missing, 0U) << missing;
  EXPECT_EQ(radio_info().caps & ~(STROBE | AT_TIME | RX_SCAN | CCA), 0U) << "a retired capability bit is sent as 0";
}

TEST(Sx1262Info, TheLargestFrameFitsOneQueuedRxEvent) {
  const std::vector<uint8_t> payload(MAX_PAYLOAD_BYTES, 0xA5);
  kite::codec::RxFrame rx;
  rx.payload = payload.data();
  rx.payload_len = MAX_PAYLOAD_BYTES;
  uint8_t body[kite::core::MAX_EVENT_BODY];
  kite::codec::ByteWriter w(body, sizeof(body));
  ASSERT_TRUE(kite::codec::encode(rx, w));
  EXPECT_EQ(w.size(), kite::core::MAX_EVENT_BODY);  // the limit is exact: one byte more would not fit
  EXPECT_GE(MAX_PAYLOAD_BYTES, 48);                 // io 868 MHz frames
  EXPECT_LE(MAX_PAYLOAD_BYTES, 186);                // spec §4
  const std::vector<uint8_t> one_more(MAX_PAYLOAD_BYTES + 1U, 0xA5);
  rx.payload = one_more.data();
  rx.payload_len = static_cast<uint8_t>(one_more.size());
  kite::codec::ByteWriter w2(body, sizeof(body));
  EXPECT_FALSE(kite::codec::encode(rx, w2));
}

}  // namespace
