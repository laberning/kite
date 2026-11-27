/// @file profile_802154_test.cpp
/// @brief `core/profile_802154.h`: the channel rule (spec §1) and the frame timing that
/// `scenarios.yaml` pins (spec §12: 32 µs per byte, `sync_us` = start + 160 µs).
/// @ingroup kite_tests

#include "core/profile_802154.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::core::ieee802154;

TEST(Profile802154, EveryChannelCentreIsAccepted) {
  for (uint32_t channel = CHANNEL_MIN; channel <= CHANNEL_MAX; channel++)
    EXPECT_TRUE(is_channel_centre(channel_centre_hz(channel))) << "channel " << channel;
}

TEST(Profile802154, ChannelCentresMatchTheSpecFormula) {
  EXPECT_EQ(channel_centre_hz(11), 2405000000u);
  EXPECT_EQ(channel_centre_hz(20), 2450000000u);  // vector constant CH20
  EXPECT_EQ(channel_centre_hz(26), 2480000000u);
}

TEST(Profile802154, OneHertzOffACentreIsRejected) {
  for (uint32_t channel = CHANNEL_MIN; channel <= CHANNEL_MAX; channel++) {
    EXPECT_FALSE(is_channel_centre(channel_centre_hz(channel) + 1)) << "channel " << channel;
    EXPECT_FALSE(is_channel_centre(channel_centre_hz(channel) - 1)) << "channel " << channel;
  }
}

TEST(Profile802154, FrequenciesOutsideTheBandAreRejected) {
  EXPECT_FALSE(is_channel_centre(0));
  EXPECT_FALSE(is_channel_centre(2400000000u));  // channel 10 does not exist
  EXPECT_FALSE(is_channel_centre(2485000000u));  // one step above channel 26
  EXPECT_FALSE(is_channel_centre(868950000u));
  EXPECT_FALSE(is_channel_centre(2452500000u));  // between two centres
}

TEST(Profile802154, SyncTimeIsPreamblePlusSfd) { EXPECT_EQ(SYNC_US, 160u); }

TEST(Profile802154, AirtimeMatchesTheScenarioFrame) {
  // scenarios.yaml ordering_around_tx: a 14-byte PSDU + 2 FCS starts at 0, SFD ends at 160, ends at 704.
  EXPECT_EQ(airtime_us(16), 704u);
  EXPECT_EQ(tx_airtime_us(14), 704u);
}

TEST(Profile802154, StrobeFrameAirtime) {
  // The io strobe template is 3 bytes (+2 FCS): 11 bytes on air.
  EXPECT_EQ(tx_airtime_us(3), 352u);
}

TEST(Profile802154, MaximumFrameFitsThe127ByteBound) {
  EXPECT_EQ(MAX_PAYLOAD_BYTES, 125u);
  EXPECT_EQ(tx_airtime_us(MAX_PAYLOAD_BYTES), (4 + 1 + 1 + 127) * 32u);
}

TEST(Profile802154, DefaultSfdIsTheStandardOne) { EXPECT_EQ(DEFAULT_SFD, 0xA7); }

TEST(Profile802154, RxEndDeadlineFollowsThePhr) {
  // SFD ends at 1000; a 16-byte PSDU ends 17 bytes (PHR + PSDU) later, plus the margin.
  EXPECT_EQ(rx_end_deadline_us(1000, 16), 1000u + 17 * 32 + RX_END_MARGIN_US);
}

}  // namespace
