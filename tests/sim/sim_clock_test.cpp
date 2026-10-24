/// @file sim_clock_test.cpp
/// @brief `sim/sim_clock.h` and `sim/sim_platform.h`: events in time order, at the time they are
/// due, and the platform's alarm on top of them.
/// @ingroup kite_tests

#include "sim/sim_clock.h"

#include "sim/sim_platform.h"

#include <gtest/gtest.h>

#include <vector>

namespace {

using kite::sim::SimClock;
using kite::sim::SimPlatform;

TEST(SimClock, EventsRunInTimeOrderNotSchedulingOrder) {
  SimClock clock;
  std::vector<int> order;
  clock.at(300, [&] { order.push_back(3); });
  clock.at(100, [&] { order.push_back(1); });
  clock.at(200, [&] { order.push_back(2); });
  clock.advance_to(1000);
  EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
}

TEST(SimClock, EventsDueAtTheSameTimeRunInSchedulingOrder) {
  SimClock clock;
  std::vector<int> order;
  for (int i = 0; i < 5; i++)
    clock.at(100, [&, i] { order.push_back(i); });
  clock.advance_to(100);
  EXPECT_EQ(order, (std::vector<int>{0, 1, 2, 3, 4}));
}

TEST(SimClock, TheClockStandsAtTheEventsTimeWhileItRuns) {
  SimClock clock;
  std::vector<uint64_t> seen;
  clock.at(250, [&] { seen.push_back(clock.now_us()); });
  clock.at(700, [&] { seen.push_back(clock.now_us()); });
  clock.advance_to(1000);
  EXPECT_EQ(seen, (std::vector<uint64_t>{250, 700}));
  EXPECT_EQ(clock.now_us(), 1000U);
}

TEST(SimClock, AnEventDueAtTheTargetRunsAndOneAfterItDoesNot) {
  SimClock clock;
  int ran = 0;
  clock.at(100, [&] { ran++; });
  clock.at(101, [&] { ran += 10; });
  clock.advance_to(100);
  EXPECT_EQ(ran, 1);
  EXPECT_EQ(clock.pending(), 1U);
}

TEST(SimClock, AnEventMayScheduleAnotherThatFallsInTheSameAdvance) {
  SimClock clock;
  std::vector<uint64_t> seen;
  clock.at(100, [&] {
    seen.push_back(clock.now_us());
    clock.at(150, [&] { seen.push_back(clock.now_us()); });
    clock.at(100, [&] { seen.push_back(clock.now_us()); });  // due now: runs after this one
  });
  clock.advance_to(200);
  EXPECT_EQ(seen, (std::vector<uint64_t>{100, 100, 150}));
}

TEST(SimClock, AnEventInThePastRunsAtTheCurrentTime) {
  SimClock clock;
  clock.advance_to(500);
  uint64_t seen = 0;
  clock.at(100, [&] { seen = clock.now_us(); });
  clock.advance(0);
  EXPECT_EQ(seen, 500U);
}

TEST(SimClock, ACancelledEventNeverRunsAndCancelIsReportedOnce) {
  SimClock clock;
  bool ran = false;
  const auto id = clock.at(100, [&] { ran = true; });
  EXPECT_TRUE(clock.cancel(id));
  EXPECT_FALSE(clock.cancel(id));
  clock.advance_to(200);
  EXPECT_FALSE(ran);
}

TEST(SimClock, AnEventCanCancelALaterOneDueInTheSameAdvance) {
  SimClock clock;
  bool later_ran = false;
  SimClock::EventId later = 0;
  clock.at(100, [&] { clock.cancel(later); });
  later = clock.at(150, [&] { later_ran = true; });
  clock.advance_to(200);
  EXPECT_FALSE(later_ran);
}

TEST(SimClock, CancellingAnEventThatAlreadyRanFails) {
  SimClock clock;
  const auto id = clock.at(10, [] {});
  clock.advance_to(20);
  EXPECT_FALSE(clock.cancel(id));
}

TEST(SimClock, TimeNeverRunsBackwards) {
  SimClock clock;
  clock.advance_to(500);
  clock.advance_to(100);
  EXPECT_EQ(clock.now_us(), 500U);
}

TEST(SimClock, StopEndsTheAdvanceAfterTheEventThatCalledItAndTheTimeStaysThere) {
  SimClock clock;
  std::vector<uint64_t> ran;
  clock.at(100, [&] { ran.push_back(100); });
  clock.at(200, [&] {
    ran.push_back(200);
    clock.stop();
  });
  clock.at(300, [&] { ran.push_back(300); });
  clock.advance_to(1000);
  EXPECT_EQ(ran, (std::vector<uint64_t>{100, 200}));
  EXPECT_EQ(clock.now_us(), 200U);  // not 1000: the simulation stopped where things happened
  clock.advance_to(1000);           // and it goes on from there
  EXPECT_EQ(ran, (std::vector<uint64_t>{100, 200, 300}));
  EXPECT_EQ(clock.now_us(), 1000U);
}

TEST(SimClock, AStopRunsTheAfterEventActionFirst) {
  SimClock clock;
  bool hook_ran = false;
  clock.set_after_event([&] { hook_ran = true; });
  clock.at(100, [&] { clock.stop(); });
  clock.advance_to(1000);
  EXPECT_TRUE(hook_ran);
}

TEST(SimClock, AStopOutsideAnAdvanceDoesNotEndTheNextOne) {
  SimClock clock;
  int ran = 0;
  clock.stop();
  clock.at(100, [&] { ran++; });
  clock.advance_to(1000);
  EXPECT_EQ(ran, 1);
  EXPECT_EQ(clock.now_us(), 1000U);
}

TEST(SimClock, TheAfterEventHookRunsAfterEachEventAtItsTime) {
  SimClock clock;
  std::vector<std::pair<char, uint64_t>> log;
  clock.set_after_event([&] { log.emplace_back('h', clock.now_us()); });
  clock.at(100, [&] { log.emplace_back('a', clock.now_us()); });
  clock.at(200, [&] { log.emplace_back('b', clock.now_us()); });
  clock.advance_to(300);
  EXPECT_EQ(log, (std::vector<std::pair<char, uint64_t>>{{'a', 100}, {'h', 100}, {'b', 200}, {'h', 200}}));
}

// === The platform on the clock ===

TEST(SimPlatform, NowIsTheLow32BitsOfTheClock) {
  SimClock clock;
  SimPlatform platform(clock);
  clock.advance_to((1ULL << 32) + 5);
  EXPECT_EQ(platform.now_us(), 5U);
}

TEST(SimPlatform, UptimeCountsMillisecondsSinceBoot) {
  SimClock clock;
  clock.advance_to(10000);
  SimPlatform platform(clock);
  clock.advance(2500);
  EXPECT_EQ(platform.uptime_ms(), 2U);
  platform.reboot(::bridle::ResetCause::SOFT);
  EXPECT_EQ(platform.uptime_ms(), 0U);
}

TEST(SimPlatform, TheAlarmFiresOnceAtItsTime) {
  SimClock clock;
  SimPlatform platform(clock);
  int fired = 0;
  uint64_t at = 0;
  auto fn = [](void *self) {
    auto *test = static_cast<std::pair<int *, std::pair<uint64_t *, SimClock *>> *>(self);
    (*test->first)++;
    *test->second.first = test->second.second->now_us();
  };
  std::pair<int *, std::pair<uint64_t *, SimClock *>> context{&fired, {&at, &clock}};
  platform.call_at(250, fn, &context);
  clock.advance_to(249);
  EXPECT_EQ(fired, 0);
  clock.advance_to(1000);
  EXPECT_EQ(fired, 1);
  EXPECT_EQ(at, 250U);
}

TEST(SimPlatform, ANewCallReplacesThePreviousAndCancelStopsIt) {
  SimClock clock;
  SimPlatform platform(clock);
  int first = 0;
  int second = 0;
  platform.call_at(100, [](void *p) { (*static_cast<int *>(p))++; }, &first);
  platform.call_at(200, [](void *p) { (*static_cast<int *>(p))++; }, &second);
  clock.advance_to(150);
  EXPECT_EQ(first, 0);
  clock.advance_to(250);
  EXPECT_EQ(second, 1);
  platform.call_at(300, [](void *p) { (*static_cast<int *>(p))++; }, &first);
  platform.cancel_call();
  clock.advance_to(400);
  EXPECT_EQ(first, 0);
}

TEST(SimPlatform, ATimeThatHasPassedFiresAtTheNextAdvanceAtTheCurrentTime) {
  SimClock clock;
  SimPlatform platform(clock);
  clock.advance_to(500);
  int fired = 0;
  platform.call_at(100, [](void *p) { (*static_cast<int *>(p))++; }, &fired);
  clock.advance(0);
  EXPECT_EQ(fired, 1);
  EXPECT_EQ(clock.now_us(), 500U);
}

TEST(SimPlatform, TheAlarmSurvivesTheWrapOfTheCoreClock) {
  SimClock clock;
  SimPlatform platform(clock);
  clock.advance_to(0xFFFFFF00ULL);
  int fired = 0;
  platform.call_at(0x100, [](void *p) { (*static_cast<int *>(p))++; }, &fired);  // 512 µs ahead, past the wrap
  clock.advance(511);
  EXPECT_EQ(fired, 0);
  clock.advance(1);
  EXPECT_EQ(fired, 1);
}

TEST(SimPlatform, ResetAndBootloaderRequestsAreRecordedAndTakenOnce) {
  SimClock clock;
  SimPlatform platform(clock);
  EXPECT_FALSE(platform.take_reset_request());
  platform.soft_reset();
  EXPECT_TRUE(platform.take_reset_request());
  EXPECT_FALSE(platform.take_reset_request());
  platform.enter_bootloader();
  EXPECT_TRUE(platform.take_bootloader_request());
  EXPECT_FALSE(platform.take_bootloader_request());
}

TEST(SimPlatform, RebootCancelsTheAlarmAndSetsTheResetCause) {
  SimClock clock;
  SimPlatform platform(clock);
  int fired = 0;
  platform.call_at(100, [](void *p) { (*static_cast<int *>(p))++; }, &fired);
  platform.soft_reset();
  platform.reboot(::bridle::ResetCause::SOFT);
  clock.advance_to(200);
  EXPECT_EQ(fired, 0);
  EXPECT_EQ(platform.reset_cause(), ::bridle::ResetCause::SOFT);
  EXPECT_FALSE(platform.take_reset_request());
}

TEST(SimPlatform, CriticalSectionsDoNothingAndNest) {
  SimClock clock;
  SimPlatform platform(clock);
  const uint32_t outer = platform.enter_critical();
  const uint32_t inner = platform.enter_critical();
  platform.exit_critical(inner);
  platform.exit_critical(outer);
}

}  // namespace
