/// @file critical_meter_test.cpp
/// @brief `core/critical_meter.h`: the longest critical section, and a section the report leaves out of it.
/// @ingroup kite_tests

#include "core/critical_meter.h"

#include <gtest/gtest.h>

namespace {

using kite::core::CriticalMeter;

TEST(CriticalMeter, IsEmptyBeforeTheFirstSection) {
  const CriticalMeter meter;
  EXPECT_EQ(meter.max_us(), 0U);
  EXPECT_EQ(meter.max_entry(), 0U);
  EXPECT_EQ(meter.max_exit(), 0U);
}

TEST(CriticalMeter, KeepsTheLongestSectionAndItsCallers) {
  CriticalMeter meter;
  meter.enter(1000, 0xA1);
  meter.exit(1040, 0xA2);
  meter.enter(2000, 0xB1);
  meter.exit(2300, 0xB2);
  meter.enter(3000, 0xC1);
  meter.exit(3100, 0xC2);
  EXPECT_EQ(meter.max_us(), 300U);
  EXPECT_EQ(meter.max_entry(), 0xB1U);
  EXPECT_EQ(meter.max_exit(), 0xB2U);
}

TEST(CriticalMeter, ASectionAcrossTheClockWrapHasItsRealLength) {
  CriticalMeter meter;
  meter.enter(0xFFFFFFF0U, 1);
  meter.exit(0x00000020U, 2);
  EXPECT_EQ(meter.max_us(), 48U);
}

TEST(CriticalMeter, AnExcludedSectionIsNotRecordedHoweverLongItIs) {
  CriticalMeter meter;
  meter.enter(0, 0xA1);
  meter.exit(50, 0xA2);
  meter.exclude_next();
  meter.enter(1000, 0xB1);  // the development report's own section
  meter.exit(1170, 0xB2);
  EXPECT_EQ(meter.max_us(), 50U);
  EXPECT_EQ(meter.max_entry(), 0xA1U);
}

TEST(CriticalMeter, TheExclusionCoversOnlyTheNextSection) {
  CriticalMeter meter;
  meter.exclude_next();
  meter.enter(0, 1);
  meter.exit(170, 2);
  meter.enter(1000, 3);  // an ordinary section after it is measured again
  meter.exit(1120, 4);
  EXPECT_EQ(meter.max_us(), 120U);
  EXPECT_EQ(meter.max_entry(), 3U);
}

TEST(CriticalMeter, ASectionKeepsItsOwnExclusionWhenTheNextRequestComesInsideIt) {
  CriticalMeter meter;
  meter.enter(0, 1);
  meter.exclude_next();  // asked inside a measured section: it belongs to the section after it
  meter.exit(80, 2);
  EXPECT_EQ(meter.max_us(), 80U);
  meter.enter(100, 3);
  meter.exit(400, 4);
  EXPECT_EQ(meter.max_us(), 80U);
}

}  // namespace
