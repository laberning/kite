/// @file bounded_wait_test.cpp
/// @brief `core::wait_for()` and the SPIM wait limit (`models/nrf52840_spim.h`): a wait on a register ends at its
/// limit when the register never changes, also across the `t_us` wrap, and the limit follows from the transfer time of
/// the longest frame at the SPI clock. The SPIM is a double: a flag that is set at a chosen time of a fake clock.
/// @ingroup kite_tests

#include "core/bounded_wait.h"

#include "models/nrf52840_spim.h"

#include <gtest/gtest.h>

#include <cstdint>

namespace {

using kite::core::wait_for;
using namespace kite::models::nrf52840;

/// The longest frame the SX126x bus carries and the SPI clock it runs at: what the port's limit is derived from.
constexpr size_t MAX_FRAME = 160;
constexpr uint32_t SPIM_CLOCK_HZ = 8000000;

/// A SPIM `END` event on a clock: the flag rises when the clock reaches @c end_at_us, or never.
struct FakeSpim {
  uint32_t clock_us;         ///< The fake `t_us` clock; each look at it is 1 µs later.
  uint32_t end_at_us;        ///< When `EVENTS_END` is set.
  bool never{false};         ///< The SPIM is stuck: `EVENTS_END` is never set.
  uint32_t looks_at_end{0};  ///< How many times the wait looked at the event.
  uint32_t jump_at_us{0};    ///< The clock jumps by @c jump_us when it first reaches this time (an interrupt ran)...
  uint32_t jump_us{0};       ///< ... this far.
  bool jumped{false};        ///< The jump has happened.

  uint32_t now() {
    if (!jumped && jump_us != 0 && clock_us >= jump_at_us) {
      jumped = true;
      clock_us += jump_us;
    }
    return clock_us++;
  }
  bool end() {
    looks_at_end++;
    return !never && static_cast<int32_t>(clock_us - end_at_us) >= 0;
  }
};

TEST(SpimWaitLimit, IsTheTransferTimeOfTheLongestFrameAndTheMargin) {
  EXPECT_EQ(spim_transfer_us(MAX_FRAME, SPIM_CLOCK_HZ), 160U) << "160 bytes of 8 SCK periods at 8 MHz";
  EXPECT_EQ(spim_transfer_us(1, SPIM_CLOCK_HZ), 1U);
  EXPECT_EQ(spim_transfer_us(1, 3000000), 3U) << "rounded up: 2.67 us";
  EXPECT_EQ(spim_wait_limit_us(MAX_FRAME, SPIM_CLOCK_HZ), 160U + SPIM_WAIT_MARGIN_US);
  EXPECT_GT(SPIM_WAIT_MARGIN_US, 100U) << "more than ADR 0005's critical-section budget";
}

TEST(SpimWait, ASpimThatEndsInItsTransferTimeEndsTheWait) {
  FakeSpim spim{1000, 1000 + spim_transfer_us(MAX_FRAME, SPIM_CLOCK_HZ)};
  EXPECT_TRUE(
      wait_for([&] { return spim.end(); }, spim_wait_limit_us(MAX_FRAME, SPIM_CLOCK_HZ), [&] { return spim.now(); }));
}

TEST(SpimWait, ASpimThatNeverEndsFailsTheWaitAtItsLimitAndNotMuchLater) {
  FakeSpim spim{0xFFFFFF00U, 0, true};  // also across the wrap of the clock
  const uint32_t started = spim.clock_us;
  const uint32_t limit = spim_wait_limit_us(MAX_FRAME, SPIM_CLOCK_HZ);
  EXPECT_FALSE(wait_for([&] { return spim.end(); }, limit, [&] { return spim.now(); }));
  EXPECT_GE(spim.clock_us - started, limit) << "not before the limit";
  EXPECT_LE(spim.clock_us - started, limit + 3) << "and at it";
  EXPECT_LE(spim.looks_at_end, limit + 3) << "the wait polled, it did not run away";
}

TEST(SpimWait, ASpimThatEndedWhileAnInterruptHeldTheWaitUpBeyondItsLimitStillSucceeds) {
  const uint32_t limit = spim_wait_limit_us(MAX_FRAME, SPIM_CLOCK_HZ);
  FakeSpim spim{0, 200};
  spim.jump_at_us = 100;  // an interrupt runs far longer than the limit...
  spim.jump_us = 10 * limit;
  EXPECT_TRUE(wait_for([&] { return spim.end(); }, limit, [&] { return spim.now(); }))
      << "... while the event came true: the last look at it decides";
}

}  // namespace
