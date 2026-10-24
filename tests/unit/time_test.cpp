/// @file time_test.cpp
/// @brief `core/time.h`: comparisons and spans across the 2^32 wrap of `t_us`, and ns -> µs rounding.
/// @ingroup kite_tests

#include "core/time.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::core;

constexpr TimeUs NEAR_WRAP = 0xFFFFFF00u;  // 256 µs before the counter wraps

TEST(Time, ElapsedCountsAcrossTheWrap) {
  EXPECT_EQ(elapsed_us(NEAR_WRAP, 100), 356u);
  EXPECT_EQ(elapsed_us(1000, 1500), 500u);
  EXPECT_EQ(elapsed_us(7, 7), 0u);
}

TEST(Time, IsBeforeAcrossTheWrap) {
  EXPECT_TRUE(is_before(NEAR_WRAP, 100));  // wrapped: 100 is later
  EXPECT_FALSE(is_before(100, NEAR_WRAP));
  EXPECT_TRUE(is_before(10, 11));
  EXPECT_FALSE(is_before(11, 11));  // strictly
  EXPECT_TRUE(is_at_or_after(11, 11));
  EXPECT_TRUE(is_at_or_after(100, NEAR_WRAP));
  EXPECT_FALSE(is_at_or_after(NEAR_WRAP, 100));
}

TEST(Time, SignedDiffIsNegativeWhenEarlier) {
  EXPECT_EQ(signed_diff_us(5, 9), -4);
  EXPECT_EQ(signed_diff_us(100, NEAR_WRAP), 356);
  EXPECT_EQ(signed_diff_us(NEAR_WRAP, 100), -356);
}

TEST(Time, IsBeforeHoldsUpToHalfTheRange) {
  EXPECT_TRUE(is_before(0, 0x7FFFFFFFu));   // the last span still ordered as "later"
  EXPECT_FALSE(is_before(0, 0x80000001u));  // past half the range the order flips: 0 now looks later
}

TEST(Time, AddUsWrapsAndAcceptsNegativeDeltas) {
  EXPECT_EQ(add_us(NEAR_WRAP, 356), 100u);
  EXPECT_EQ(add_us(100, -356), NEAR_WRAP);
  EXPECT_EQ(add_us(50, 0), 50u);
}

TEST(Time, FloorDivRoundsTowardNegativeInfinity) {
  EXPECT_EQ(floor_div(7, 2), 3);
  EXPECT_EQ(floor_div(-7, 2), -4);
  EXPECT_EQ(floor_div(-8, 2), -4);  // exact quotients are not adjusted
  EXPECT_EQ(floor_div(0, 5), 0);
  EXPECT_EQ(floor_div(-1, 976563), -1);
}

TEST(Time, NsToUsRoundsToNearestHalfUp) {
  EXPECT_EQ(ns_to_us_rounded(0), 0);
  EXPECT_EQ(ns_to_us_rounded(499), 0);
  EXPECT_EQ(ns_to_us_rounded(500), 1);
  EXPECT_EQ(ns_to_us_rounded(976563), 977);
  EXPECT_EQ(ns_to_us_rounded(1499), 1);
  EXPECT_EQ(ns_to_us_rounded(1500), 2);
}

TEST(Time, NsToUsRoundsNegativeValuesTheSameWay) {
  EXPECT_EQ(ns_to_us_rounded(-499), 0);
  EXPECT_EQ(ns_to_us_rounded(-500), 0);  // half up: -0.5 -> 0
  EXPECT_EQ(ns_to_us_rounded(-501), -1);
  EXPECT_EQ(ns_to_us_rounded(-1500), -1);
  EXPECT_EQ(ns_to_us_rounded(-1501), -2);
  EXPECT_EQ(ns_to_us_rounded(-976563), -977);
}

TEST(Time, UsToNsIsExact) { EXPECT_EQ(us_to_ns(1344), 1344000); }

}  // namespace
