/// @file report_schedule_test.cpp
/// @brief `core/report_schedule.h`: a development report goes out a period after the reader starts listening, then
/// only on a change, and never while nobody listens.
/// @ingroup kite_tests

#include "core/report_schedule.h"

#include <gtest/gtest.h>

namespace {

using kite::core::ReportSchedule;

constexpr uint32_t PERIOD_US = 5000;

const auto CHANGED = [] { return true; };
const auto UNCHANGED = [] { return false; };

TEST(ReportSchedule, IsNeverDueWhileNobodyListens) {
  ReportSchedule schedule(PERIOD_US);
  for (uint32_t t = 0; t < 4 * PERIOD_US; t += 1000)
    EXPECT_FALSE(schedule.due(false, t, CHANGED));
}

TEST(ReportSchedule, TheFirstReportComesAPeriodAfterListeningStartsEvenUnchanged) {
  ReportSchedule schedule(PERIOD_US);
  EXPECT_FALSE(schedule.due(true, 100000, UNCHANGED));  // `log` enabled: the host is still configuring
  EXPECT_FALSE(schedule.due(true, 100000 + PERIOD_US - 1, CHANGED));
  EXPECT_TRUE(schedule.due(true, 100000 + PERIOD_US, UNCHANGED));
}

TEST(ReportSchedule, AfterTheFirstReportOnlyAChangeAfterAPeriodIsDue) {
  ReportSchedule schedule(PERIOD_US);
  schedule.due(true, 0, UNCHANGED);
  ASSERT_TRUE(schedule.due(true, PERIOD_US, UNCHANGED));
  EXPECT_FALSE(schedule.due(true, 2 * PERIOD_US - 1, CHANGED));
  EXPECT_FALSE(schedule.due(true, 3 * PERIOD_US, UNCHANGED));
  EXPECT_TRUE(schedule.due(true, 3 * PERIOD_US, CHANGED));
}

TEST(ReportSchedule, ListeningAgainBringsAnotherFirstReport) {
  ReportSchedule schedule(PERIOD_US);
  schedule.due(true, 0, UNCHANGED);
  ASSERT_TRUE(schedule.due(true, PERIOD_US, UNCHANGED));
  EXPECT_FALSE(schedule.due(false, 2 * PERIOD_US, CHANGED));   // a run with `log` off
  EXPECT_FALSE(schedule.due(true, 9 * PERIOD_US, UNCHANGED));  // a bench enables `log` after the run
  EXPECT_TRUE(schedule.due(true, 10 * PERIOD_US, UNCHANGED));  // and reads what the run left, unchanged or not
}

TEST(ReportSchedule, AsksForAChangeOnlyOnceAPeriodHasPassed) {
  ReportSchedule schedule(PERIOD_US);
  int asked = 0;
  const auto counting = [&asked] {
    asked++;
    return false;
  };
  schedule.due(true, 0, counting);
  schedule.due(true, PERIOD_US, counting);  // the first report: due without asking
  schedule.due(true, PERIOD_US + 1, counting);
  EXPECT_EQ(asked, 0);
  schedule.due(true, 2 * PERIOD_US, counting);
  EXPECT_EQ(asked, 1);
}

TEST(ReportSchedule, ThePeriodHoldsAcrossTheClockWrap) {
  ReportSchedule schedule(PERIOD_US);
  schedule.due(true, 0xFFFFF000U, UNCHANGED);
  EXPECT_FALSE(schedule.due(true, 0xFFFFF000U + PERIOD_US - 1, UNCHANGED));
  EXPECT_TRUE(schedule.due(true, 0xFFFFF000U + PERIOD_US, UNCHANGED));
}

}  // namespace
