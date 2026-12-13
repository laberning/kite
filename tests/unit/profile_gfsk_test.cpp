/// @file profile_gfsk_test.cpp
/// @brief `core/profile_gfsk.h`: the airtimes that `scenarios.yaml` pins (spec §12: 8 / `bitrate_bps`
/// per bit), without 32-bit overflow, and the `preamble_detect_bits` rule of spec §4.
/// @ingroup kite_tests

#include "core/profile_gfsk.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::core::gfsk;

constexpr uint32_t IO868_BITRATE = 38400;

TEST(ProfileGfsk, AByteTakesEightBitTimes) {
  EXPECT_EQ(bytes_us(1, IO868_BITRATE), 208U);  // 208.33 µs, to the nearest
  EXPECT_EQ(bytes_us(0, IO868_BITRATE), 0U);
  EXPECT_EQ(bytes_us(3, 8000), 3000U);
}

TEST(ProfileGfsk, TheScenariosAirTimesFollowFromTheBitRate) {
  // scenarios.yaml: a 1024-byte preamble, a 3-byte sync word and 48 bytes.
  EXPECT_EQ(airtime_us(1024, 3, 0, IO868_BITRATE), 213958U);   // sync_us
  EXPECT_EQ(airtime_us(1024, 3, 48, IO868_BITRATE), 223958U);  // end_us
  EXPECT_EQ(airtime_us(8, 3, 48, IO868_BITRATE), 12292U);
  EXPECT_EQ(airtime_us(480, 0, 0, IO868_BITRATE), 100000U);  // the preamble-only carrier
}

TEST(ProfileGfsk, TheLongestPreambleDoesNotOverflow32Bits) {
  // 4096 bytes at 38.4 kb/s: 4096 * 8e6 does not fit 32 bits.
  EXPECT_EQ(bytes_us(4096, IO868_BITRATE), 853333U);
  EXPECT_EQ(bytes_us(8191, 100), 655280000U);  // the chip's longest preamble at a very low rate
}

TEST(ProfileGfsk, ABitRateOfZeroHasNoAirTime) { EXPECT_EQ(bytes_us(100, 0), 0U); }

TEST(ProfileGfsk, TheEndDeadlineIsTheSyncEndPlusTheCapturedBytesAndTheMargin) {
  EXPECT_EQ(rx_end_deadline_us(1000, 48, IO868_BITRATE, 700), 1000U + 10000U + 700U);
}

TEST(ProfileGfsk, TheEndDeadlineWrapsWithTheClock) {
  EXPECT_EQ(rx_end_deadline_us(0xFFFFFF00U, 48, IO868_BITRATE, 700), 0xFFFFFF00U + 10000U + 700U);
}

TEST(ProfileGfsk, PreambleDetectBitsAreMultiplesOfEightFromEightToThirtyTwo) {
  for (uint32_t bits : {8U, 16U, 24U, 32U})
    EXPECT_TRUE(is_preamble_detect_bits(bits)) << bits;
  for (uint32_t bits : {0U, 4U, 7U, 9U, 12U, 33U, 40U, 64U})
    EXPECT_FALSE(is_preamble_detect_bits(bits)) << bits;
}

TEST(ProfileGfsk, TheLongestSyncWaitOutlastsTheLongestPreambleThe868CoprocessorSends) {
  EXPECT_GT(SYNC_TIMEOUT_MAX_US, bytes_us(4096, IO868_BITRATE));
  EXPECT_GE(SYNC_TIMEOUT_MAX_US, 1000000U);  // spec §4: at least 1 s
}

TEST(ProfileGfsk, TheRequiredParamBitsAreDistinctAndCoverTheFour) {
  EXPECT_EQ(required::BITRATE | required::FDEV | required::SYNC_WORD | required::RX_CAPTURE_BYTES, required::ALL);
  EXPECT_EQ(required::ALL, 0x0F);
}

}  // namespace
