/// @file longest_span_test.cpp
/// @brief `core/longest_span.h`: the longest span and what ran in it, also across the `t_us` wrap.
/// @ingroup kite_tests

#include "core/longest_span.h"

#include <gtest/gtest.h>

namespace {

using kite::core::LongestSpan;

TEST(LongestSpan, IsEmptyBeforeTheFirstRecord) {
  const LongestSpan span;
  EXPECT_EQ(span.max_us(), 0U);
  EXPECT_EQ(span.what(), 0U);
}

TEST(LongestSpan, KeepsTheLongestSpanAndWhatRanInIt) {
  LongestSpan span;
  span.record(1000, 1040, 0xA);
  span.record(2000, 2300, 0xB);
  span.record(3000, 3100, 0xC);
  EXPECT_EQ(span.max_us(), 300U);
  EXPECT_EQ(span.what(), 0xBU);
}

TEST(LongestSpan, ASpanEqualToTheLongestKeepsTheFirstOnesIdentifier) {
  LongestSpan span;
  span.record(0, 50, 1);
  span.record(500, 550, 2);
  EXPECT_EQ(span.what(), 1U);
}

TEST(LongestSpan, ASpanAcrossTheClockWrapHasItsRealLength) {
  LongestSpan span;
  span.record(0xFFFFFFF0U, 0x00000020U, 7);  // 48 µs through the wrap
  EXPECT_EQ(span.max_us(), 48U);
  EXPECT_EQ(span.what(), 7U);
}

TEST(LongestSpan, AZeroLengthSpanIsRecordedAsZero) {
  LongestSpan span;
  span.record(77, 77, 9);
  EXPECT_EQ(span.max_us(), 0U);
}

}  // namespace
