/// @file nrf52840_reset_test.cpp
/// @brief The reset reason register as a Bridle `reset_cause`: every RESETREAS bit.
/// @ingroup kite_tests

#include "models/nrf52840_reset.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::models::nrf52840;

TEST(Nrf52840Reset, EveryResetreasBitMapsToItsCause) {
  EXPECT_EQ(reset_cause_from_resetreas(0), bridle::ResetCause::POWER_ON);
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::RESETPIN), bridle::ResetCause::PIN);
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::DOG), bridle::ResetCause::WATCHDOG);
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::SREQ), bridle::ResetCause::SOFT);
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::LOCKUP), bridle::ResetCause::WATCHDOG);
}

TEST(Nrf52840Reset, ResetreasBitsThatAreNotResetsReportPowerOn) {
  EXPECT_EQ(reset_cause_from_resetreas(1u << 16), bridle::ResetCause::POWER_ON);  // wake from System OFF
}

TEST(Nrf52840Reset, ResetreasPrioritisesWatchdogThenSoftThenPin) {
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::DOG | resetreas::SREQ | resetreas::RESETPIN),
            bridle::ResetCause::WATCHDOG);
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::SREQ | resetreas::RESETPIN), bridle::ResetCause::SOFT);
}

}  // namespace
