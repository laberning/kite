/// @file timer_queue_test.cpp
/// @brief `core/timer_queue.h`: firing order, equal deadlines, re-arm and cancel, callbacks that
/// arm timers, and the wrap of the `t_us` clock.
/// @ingroup kite_tests

#include "core/timer_queue.h"

#include "support/fake_hal.h"

#include <gtest/gtest.h>

namespace {

using kite::core::TimerQueue;
using kite::test::FakePlatform;

/// Records "name@time" in a shared log when it fires, and can arm another timer.
struct Probe {
  Probe(TimerQueue &queue, FakePlatform &platform, std::vector<std::string> &log, std::string name)
      : queue(queue), platform(platform), log(log), name(std::move(name)), timer(&Probe::fire, this) {}
  static void fire(void *self) {
    auto *p = static_cast<Probe *>(self);
    p->log.push_back(p->name + "@" + std::to_string(p->platform.now_us()));
    if (p->then != nullptr)
      p->queue.arm(p->then->timer, p->platform.now_us() + p->then_after_us);
  }
  TimerQueue &queue;
  FakePlatform &platform;
  std::vector<std::string> &log;
  std::string name;
  TimerQueue::Timer timer;
  Probe *then{nullptr};
  uint32_t then_after_us{0};
};

class TimerQueueTest : public ::testing::Test {
 protected:
  FakePlatform platform;
  TimerQueue queue{platform};
  std::vector<std::string> log;
  Probe make(const char *name) { return Probe(queue, platform, log, name); }
};

TEST_F(TimerQueueTest, TimersFireInDueOrderNotArmingOrder) {
  Probe a(queue, platform, log, "a"), b(queue, platform, log, "b"), c(queue, platform, log, "c");
  queue.arm(a.timer, 300);
  queue.arm(b.timer, 100);
  queue.arm(c.timer, 200);
  platform.advance(1000);
  EXPECT_EQ(log, (std::vector<std::string>{"b@100", "c@200", "a@300"}));
}

TEST_F(TimerQueueTest, EqualDeadlinesFireInArmingOrder) {
  Probe a(queue, platform, log, "a"), b(queue, platform, log, "b"), c(queue, platform, log, "c");
  queue.arm(b.timer, 500);
  queue.arm(c.timer, 500);
  queue.arm(a.timer, 500);
  platform.advance(500);
  EXPECT_EQ(log, (std::vector<std::string>{"b@500", "c@500", "a@500"}));
}

TEST_F(TimerQueueTest, TheAlarmIsProgrammedForTheEarliestTimer) {
  Probe a(queue, platform, log, "a"), b(queue, platform, log, "b");
  queue.arm(a.timer, 900);
  EXPECT_EQ(platform.alarm_at_, 900U);
  queue.arm(b.timer, 400);
  EXPECT_EQ(platform.alarm_at_, 400U);
  queue.cancel(b.timer);
  EXPECT_EQ(platform.alarm_at_, 900U);
  queue.cancel(a.timer);
  EXPECT_FALSE(platform.armed_);
}

TEST_F(TimerQueueTest, RearmingMovesTheTimer) {
  Probe a(queue, platform, log, "a");
  queue.arm(a.timer, 100);
  queue.arm(a.timer, 400);
  platform.advance(200);
  EXPECT_TRUE(log.empty());
  platform.advance(300);
  EXPECT_EQ(log, (std::vector<std::string>{"a@400"}));
  EXPECT_FALSE(a.timer.armed());
}

TEST_F(TimerQueueTest, CancelledTimerNeverFires) {
  Probe a(queue, platform, log, "a");
  queue.arm(a.timer, 100);
  EXPECT_TRUE(a.timer.armed());
  queue.cancel(a.timer);
  EXPECT_FALSE(a.timer.armed());
  platform.advance(1000);
  EXPECT_TRUE(log.empty());
  queue.cancel(a.timer);  // cancelling twice is harmless
}

TEST_F(TimerQueueTest, ACallbackMayArmAnotherTimerDueImmediately) {
  Probe a(queue, platform, log, "a"), b(queue, platform, log, "b");
  a.then = &b;
  a.then_after_us = 0;
  queue.arm(a.timer, 100);
  platform.advance(100);
  EXPECT_EQ(log, (std::vector<std::string>{"a@100", "b@100"}));
}

TEST_F(TimerQueueTest, ACallbackMayRearmItself) {
  Probe a(queue, platform, log, "a");
  a.then = &a;
  a.then_after_us = 100;
  queue.arm(a.timer, 100);
  platform.advance(350);
  EXPECT_EQ(log, (std::vector<std::string>{"a@100", "a@200", "a@300"}));
}

TEST_F(TimerQueueTest, ACallbackMayCancelALaterTimer) {
  Probe a(queue, platform, log, "a"), b(queue, platform, log, "b");
  struct Canceller {
    static void fire(void *self) {
      auto *c = static_cast<Canceller *>(self);
      c->queue->cancel(*c->victim);
    }
    TimerQueue *queue;
    TimerQueue::Timer *victim;
  } canceller{&queue, &b.timer};
  TimerQueue::Timer killer(&Canceller::fire, &canceller);
  queue.arm(killer, 100);
  queue.arm(b.timer, 100);  // same µs, armed after: the killer runs first
  platform.advance(200);
  EXPECT_TRUE(log.empty());
}

TEST_F(TimerQueueTest, LateTimersAllRunInOneAlarm) {
  Probe a(queue, platform, log, "a"), b(queue, platform, log, "b");
  queue.arm(a.timer, 100);
  queue.arm(b.timer, 110);
  platform.now_ = 500;  // the alarm was serviced late
  platform.advance(0);
  EXPECT_EQ(log, (std::vector<std::string>{"a@500", "b@500"}));
}

TEST_F(TimerQueueTest, OrderAndFiringSurviveTheClockWrap) {
  platform.now_ = 0xFFFFFF00U;
  Probe a(queue, platform, log, "a"), b(queue, platform, log, "b");
  queue.arm(b.timer, 50);           // 306 µs ahead, after the wrap
  queue.arm(a.timer, 0xFFFFFFF0U);  // 240 µs before the wrap: earlier
  platform.advance(1000);
  EXPECT_EQ(log, (std::vector<std::string>{"a@4294967280", "b@50"}));
}

TEST_F(TimerQueueTest, ClearCancelsEverything) {
  Probe a(queue, platform, log, "a"), b(queue, platform, log, "b");
  queue.arm(a.timer, 100);
  queue.arm(b.timer, 200);
  queue.clear();
  EXPECT_FALSE(a.timer.armed());
  EXPECT_FALSE(platform.armed_);
  EXPECT_EQ(queue.next(), nullptr);
}

}  // namespace

#ifdef KITE_DEV
// === The development measurement of the longest callback (built with KITE_DEV, `make unit-test-dev`) ===

namespace {

/// A timer callback that takes @c take_us on the fake clock when it runs.
struct SlowCallback {
  FakePlatform *platform;
  uint32_t take_us;
  static void run(void *self) {
    auto *s = static_cast<SlowCallback *>(self);
    s->platform->now_ += s->take_us;
  }
};

TEST_F(TimerQueueTest, TheLongestCallbackIsMeasuredWithItsAddress) {
  SlowCallback quick{&platform, 10}, slow{&platform, 250};
  TimerQueue::Timer quick_timer(&SlowCallback::run, &quick), slow_timer(&SlowCallback::run, &slow);
  EXPECT_EQ(queue.longest_callback().max_us(), 0U);
  queue.arm(quick_timer, 100);
  queue.arm(slow_timer, 200);
  platform.advance(1000);
  EXPECT_EQ(queue.longest_callback().max_us(), 250U);
  EXPECT_EQ(queue.longest_callback().what(), reinterpret_cast<uintptr_t>(&SlowCallback::run));
}

TEST_F(TimerQueueTest, TheLongestCallbackIsMeasuredAcrossTheClockWrap) {
  platform.now_ = 0xFFFFFF00U;
  SlowCallback slow{&platform, 400};
  TimerQueue::Timer timer(&SlowCallback::run, &slow);
  queue.arm(timer, 0xFFFFFF10U);
  platform.advance_to(0xFFFFFF10U + 1000);
  EXPECT_EQ(queue.longest_callback().max_us(), 400U);
}

}  // namespace
#endif
