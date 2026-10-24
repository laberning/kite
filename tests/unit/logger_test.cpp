/// @file logger_test.cpp
/// @brief `core/logger.h`: `log` only when the host enabled it and the build's level allows the
/// message, text truncated, drops counted by the queue.
/// @ingroup kite_tests

#include "core/logger.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::core;
using ::bridle::LogLevel;

class LoggerTest : public ::testing::Test {
 protected:
  Stats stats;
  EventQueue queue{stats};
  uint8_t mask{0};
  Logger logger{queue, mask};
};

TEST_F(LoggerTest, NothingIsSentUntilTheHostEnablesLog) {
  logger.log(LogLevel::ERROR, "boom");
  EXPECT_EQ(queue.size(), 0U);
  mask = ::bridle::event_mask::LOG;
  logger.log(LogLevel::ERROR, "boom");
  EXPECT_EQ(queue.size(), 1U);
}

TEST_F(LoggerTest, TheBuildLevelCapsWhatIsSent) {
  // The unit tests build at the release level (warn), like the firmware.
  static_assert(KITE_LOG_LEVEL == 2, "the host tests use the release log level");
  mask = ::bridle::event_mask::LOG;
  logger.log(LogLevel::ERROR, "e");
  logger.log(LogLevel::WARN, "w");
  logger.log(LogLevel::INFO, "i");
  logger.log(LogLevel::DEBUG, "d");
  EXPECT_EQ(queue.size(), 2U);
}

TEST_F(LoggerTest, EnabledReflectsMaskAndLevel) {
  EXPECT_FALSE(Logger::enabled(LogLevel::ERROR, 0));
  EXPECT_TRUE(Logger::enabled(LogLevel::ERROR, ::bridle::event_mask::LOG));
  EXPECT_FALSE(Logger::enabled(LogLevel::DEBUG, ::bridle::event_mask::LOG));
  EXPECT_FALSE(Logger::enabled(LogLevel::ERROR, ::bridle::event_mask::RX_ABORT));
}

TEST_F(LoggerTest, TextIsFormattedAndCarriesItsLevel) {
  mask = ::bridle::event_mask::LOG;
  logger.log(LogLevel::WARN, "value %d", 42);
  QueuedEvent e;
  ASSERT_TRUE(queue.pop(e));
  EXPECT_EQ(e.msg_type, static_cast<uint8_t>(::bridle::MsgType::LOG));
  kite::codec::Log log;
  ASSERT_TRUE(kite::codec::decode(e.body, e.len, log));
  EXPECT_EQ(log.level, static_cast<uint8_t>(LogLevel::WARN));
  EXPECT_EQ(std::string(reinterpret_cast<const char *>(log.text), log.text_len), "value 42");
}

TEST_F(LoggerTest, LongTextIsTruncated) {
  mask = ::bridle::event_mask::LOG;
  logger.log(LogLevel::ERROR, "%s", std::string(300, 'x').c_str());
  QueuedEvent e;
  ASSERT_TRUE(queue.pop(e));
  kite::codec::Log log;
  ASSERT_TRUE(kite::codec::decode(e.body, e.len, log));
  EXPECT_EQ(log.text_len, LOG_TEXT_MAX);
}

TEST_F(LoggerTest, LogsAreDroppedAndCountedWhenTheQueueIsFull) {
  mask = ::bridle::event_mask::LOG;
  for (size_t i = 0; i < EVENT_CAPACITY + 3; i++)
    logger.log(LogLevel::ERROR, "x");
  EXPECT_EQ(queue.size(), EVENT_CAPACITY);
  EXPECT_EQ(stats.log_dropped, 3U);
}

}  // namespace
