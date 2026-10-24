/// @file fake_hal_test.cpp
/// @brief The test fakes themselves, so a later test can trust them: the manual clock fires the
/// single alarm at its time and in order, a link honours its write budget.
/// @ingroup kite_tests

#include "core/critical_section.h"
#include "support/fake_hal.h"

#include <gtest/gtest.h>

namespace {

using kite::test::FakeLink;
using kite::test::FakePlatform;

/// Records the clock at each firing and can re-arm itself.
struct Alarm {
  FakePlatform *platform{nullptr};
  std::vector<uint32_t> fired_at;
  uint32_t rearm_after_us{0};
  static void fire(void *self) {
    auto *alarm = static_cast<Alarm *>(self);
    alarm->fired_at.push_back(alarm->platform->now_us());
    if (alarm->rearm_after_us != 0)
      alarm->platform->call_at(alarm->platform->now_us() + alarm->rearm_after_us, &Alarm::fire, alarm);
  }
};

TEST(FakePlatform, AlarmFiresAtItsTimeNotBefore) {
  FakePlatform platform;
  Alarm alarm{&platform, {}, 0};
  platform.call_at(500, &Alarm::fire, &alarm);
  platform.advance(499);
  EXPECT_TRUE(alarm.fired_at.empty());
  platform.advance(1);
  ASSERT_EQ(alarm.fired_at.size(), 1u);
  EXPECT_EQ(alarm.fired_at[0], 500u);
}

TEST(FakePlatform, AlarmSeesTheClockAtItsOwnTimeEvenInALongAdvance) {
  FakePlatform platform;
  Alarm alarm{&platform, {}, 0};
  platform.call_at(500, &Alarm::fire, &alarm);
  platform.advance(10000);
  ASSERT_EQ(alarm.fired_at.size(), 1u);
  EXPECT_EQ(alarm.fired_at[0], 500u);
  EXPECT_EQ(platform.now_us(), 10000u);
}

TEST(FakePlatform, ARearmedAlarmFiresInTheSameAdvance) {
  FakePlatform platform;
  Alarm alarm{&platform, {}, 100};
  platform.call_at(100, &Alarm::fire, &alarm);
  platform.advance(350);
  EXPECT_EQ(alarm.fired_at, (std::vector<uint32_t>{100, 200, 300}));
  EXPECT_TRUE(platform.armed_);
}

TEST(FakePlatform, CancelledAlarmNeverFires) {
  FakePlatform platform;
  Alarm alarm{&platform, {}, 0};
  platform.call_at(100, &Alarm::fire, &alarm);
  platform.cancel_call();
  platform.advance(1000);
  EXPECT_TRUE(alarm.fired_at.empty());
}

TEST(FakePlatform, AnAlarmInThePastFiresOnTheNextAdvance) {
  FakePlatform platform;
  platform.now_ = 1000;
  Alarm alarm{&platform, {}, 0};
  platform.call_at(900, &Alarm::fire, &alarm);
  platform.advance(0);
  EXPECT_EQ(alarm.fired_at, (std::vector<uint32_t>{1000}));
}

TEST(FakePlatform, AlarmsAcrossTheClockWrapFireInOrder) {
  FakePlatform platform;
  platform.now_ = 0xFFFFFF00u;
  Alarm alarm{&platform, {}, 0};
  platform.call_at(50, &Alarm::fire, &alarm);  // 306 µs ahead, past the wrap
  platform.advance(200);
  EXPECT_TRUE(alarm.fired_at.empty());
  platform.advance(200);
  EXPECT_EQ(alarm.fired_at, (std::vector<uint32_t>{50}));
}

TEST(CriticalSection, NestsAndRestoresOnScopeExit) {
  FakePlatform platform;
  {
    kite::core::CriticalSection outer(platform);
    EXPECT_EQ(platform.critical_depth_, 1u);
    {
      kite::core::CriticalSection inner(platform);
      EXPECT_EQ(platform.critical_depth_, 2u);
    }
    EXPECT_EQ(platform.critical_depth_, 1u);
  }
  EXPECT_EQ(platform.critical_depth_, 0u);
  EXPECT_TRUE(platform.exits_in_order_);
}

TEST(FakeLink, WriteBudgetLimitsWhatIsAccepted) {
  FakeLink link;
  link.set_write_budget(3);
  const uint8_t data[5] = {1, 2, 3, 4, 5};
  EXPECT_EQ(link.write(data, 5), 3u);
  EXPECT_EQ(link.write(data + 3, 2), 0u);
  EXPECT_EQ(link.from_core_, (std::vector<uint8_t>{1, 2, 3}));
  link.unlimited();
  EXPECT_EQ(link.write(data + 3, 2), 2u);
}

TEST(FakeLink, ReadReturnsInjectedBytesInOrder) {
  FakeLink link;
  link.inject({9, 8, 7});
  uint8_t buffer[2];
  EXPECT_EQ(link.read(buffer, 2), 2u);
  EXPECT_EQ(buffer[0], 9);
  EXPECT_EQ(link.read(buffer, 2), 1u);
  EXPECT_EQ(buffer[0], 7);
  EXPECT_EQ(link.read(buffer, 2), 0u);
}

}  // namespace
