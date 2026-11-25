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

}  // namespace
