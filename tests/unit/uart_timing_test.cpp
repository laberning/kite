/// @file uart_timing_test.cpp
/// @brief `core/uart_timing.h`: the character time of each baud rate Kite's UART offers, and of other formats.
/// @ingroup kite_tests

#include "core/uart_timing.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::core;

TEST(UartTiming, An8N1CharacterIsTenBits) { EXPECT_EQ(uart_bits_per_char(UART_8N1), 10u); }

TEST(UartTiming, CharacterTimeAtEachBuildableBaudRate) {
  EXPECT_EQ(uart_char_time_us(1000000), 10u);
  EXPECT_EQ(uart_char_time_us(921600), 11u);  // 10.85 µs, rounded up
  EXPECT_EQ(uart_char_time_us(460800), 22u);  // 21.70 µs
  EXPECT_EQ(uart_char_time_us(230400), 44u);  // 43.40 µs
  EXPECT_EQ(uart_char_time_us(115200), 87u);  // 86.81 µs
}

TEST(UartTiming, ParityAndASecondStopBitLengthenTheCharacter) {
  EXPECT_EQ(uart_bits_per_char({8, 1, 2}), 12u);
  EXPECT_EQ(uart_char_time_us(1000000, {8, 1, 2}), 12u);
  EXPECT_EQ(uart_char_time_us(1000000, {7, 0, 1}), 9u);
}

TEST(UartTiming, ExactDivisionIsNotRoundedUp) { EXPECT_EQ(uart_char_time_us(10000000), 1u); }

TEST(UartTiming, AZeroBaudRateGivesZeroNotADivisionByZero) { EXPECT_EQ(uart_char_time_us(0), 0u); }

TEST(TxIdleGap, IsTwoCharacterTimes) {
  EXPECT_EQ(TX_IDLE_CHARS, 2u);
  EXPECT_EQ(tx_idle_gap_us(1000000), 20u);
  EXPECT_EQ(tx_idle_gap_us(115200), 174u);  // two characters of 86.81 µs, each rounded up
  EXPECT_EQ(tx_idle_gap_us(0), 0u);
}

TEST(TxIdleGate, IsOpenUntilArmedAndAfterTheGapHasPassed) {
  TxIdleGate gate;
  EXPECT_TRUE(gate.open(0)) << "a link that never took its pin has nothing to wait for";
  gate.arm(1000, 20);
  EXPECT_FALSE(gate.open(1000));
  EXPECT_FALSE(gate.open(1019));
  EXPECT_TRUE(gate.open(1020));
  EXPECT_TRUE(gate.open(5000));
}

TEST(TxIdleGate, WaitsTheSameAcrossTheClockWrap) {
  TxIdleGate gate;
  gate.arm(0xFFFFFFF0u, 20);
  EXPECT_FALSE(gate.open(0xFFFFFFFFu));
  EXPECT_FALSE(gate.open(3));
  EXPECT_TRUE(gate.open(4));
}

TEST(TxIdleGate, StaysOpenWhenTheElapsedTimeWrapsLongAfterwards) {
  TxIdleGate gate;
  gate.arm(1000, 20);
  EXPECT_TRUE(gate.open(1020));
  EXPECT_TRUE(gate.open(1005))  // 2^32 + 5 µs after arm() on the wrapping clock: the elapsed time reads 5 again
      << "a gate that has opened does not close when the clock wraps";
  gate.arm(5000, 20);
  EXPECT_FALSE(gate.open(5001)) << "a new arm() waits again";
}

}  // namespace
