/// @file trace_test.cpp
/// @brief `sim/trace.h`: the output is the trace format of spec §12.1, checked against the examples
/// the spec prints (a split 145-byte message included).
/// @ingroup kite_tests

#include "bridle_protocol.h"
#include "bridle_vectors.h"
#include "core/codec/crc16.h"
#include "sim/trace.h"

#include <gtest/gtest.h>

#include <sstream>
#include <vector>

namespace {

using kite::sim::Trace;

/// The bytes of @p hex.
std::vector<uint8_t> bytes(const std::string &hex) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i < hex.size(); i += 2)
    out.push_back(static_cast<uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
  return out;
}

/// The lines of spec §12.1 that start with `[bridle]`: the examples the spec prints (a split 145-byte log of
/// 'x' text, 0x78, in two parts).
std::vector<std::string> spec_examples() {
  const auto repeat = [](const std::string &unit, int times) {
    std::string out;
    for (int i = 0; i < times; ++i)
      out += unit;
    return out;
  };
  return {"[bridle] > 1234 071101c511", "[bridle] < 1236 840b11019e36dc",
          "[bridle] < 1240 1/2 c42b03" + repeat("78", 125), "[bridle] < 1240 2/2 " + repeat("78", 15) + "6128"};
}

/// What the writer prints for one message, without the final newline.
std::string written(char direction, uint64_t t_us, const std::vector<uint8_t> &decoded) {
  std::ostringstream out;
  Trace trace(out);
  trace.message(direction, t_us, decoded.data(), decoded.size());
  std::string text = out.str();
  if (!text.empty())
    text.pop_back();
  return text;
}

/// The decoded bytes of the spec vector @p name (msg_type, seq, body, CRC).
std::vector<uint8_t> vector_message(const std::string &name) {
  for (const ::bridle::Vector &v : ::bridle::VECTORS) {
    if (name == v.name)
      return std::vector<uint8_t>(v.decoded, v.decoded + v.decoded_len);
  }
  ADD_FAILURE() << "no spec vector " << name;
  return {};
}

TEST(Trace, MatchesTheExamplesOfSpecSection12Dot1) {
  const auto examples = spec_examples();
  ASSERT_EQ(examples.size(), 4U) << "the spec prints two single lines and one split message of two parts";
  EXPECT_EQ(written('>', 1234000, vector_message("get_rssi")), examples[0]);
  EXPECT_EQ(written('<', 1236000, vector_message("rssi")), examples[1]);
  // The 145-byte log: counter 0x2b, level info, 140 bytes of text, then the CRC.
  std::vector<uint8_t> log = {static_cast<uint8_t>(::bridle::MsgType::LOG), 0x2B,
                              static_cast<uint8_t>(::bridle::LogLevel::INFO)};
  log.insert(log.end(), 140, 'x');
  const uint16_t crc = kite::codec::crc16_kermit(log.data(), log.size());
  log.push_back(static_cast<uint8_t>(crc));
  log.push_back(static_cast<uint8_t>(crc >> 8));
  ASSERT_EQ(log.size(), 145U);
  const std::string split = written('<', 1240000, log);
  EXPECT_EQ(split, examples[2] + "\n" + examples[3]);
}

TEST(Trace, TheTimeIsWholeMillisecondsRoundedDown) {
  EXPECT_EQ(written('>', 1999, bytes("aabbccdd")), "[bridle] > 1 aabbccdd");
  EXPECT_EQ(written('<', 999, bytes("aabbccdd")), "[bridle] < 0 aabbccdd");
  EXPECT_EQ(written('<', 5000000000ULL, bytes("aabbccdd")), "[bridle] < 5000000 aabbccdd");
}

TEST(Trace, AMessageOfExactlyOneLineIsNotSplit) {
  const std::string line = written('<', 0, std::vector<uint8_t>(128, 0xAB));  // 256 hex digits
  EXPECT_EQ(line.find('\n'), std::string::npos);
  EXPECT_EQ(line.find('/'), std::string::npos);
}

TEST(Trace, OneByteMoreSplitsItIntoTwoPartsThatShareDirectionAndTime) {
  const std::string text = written('<', 7000, std::vector<uint8_t>(129, 0xAB));
  const size_t newline = text.find('\n');
  ASSERT_NE(newline, std::string::npos);
  EXPECT_EQ(text.substr(0, newline).rfind("[bridle] < 7 1/2 ", 0), 0U);
  EXPECT_EQ(text.substr(newline + 1), "[bridle] < 7 2/2 ab");
}

TEST(Trace, ALongMessageIsSplitIntoNumberedPartsOfAtMost256Digits) {
  const std::string text = written('>', 0, std::vector<uint8_t>(255, 0x01));  // the largest message: 510 digits
  std::istringstream lines(text);
  std::string line;
  size_t parts = 0;
  size_t digits = 0;
  while (std::getline(lines, line)) {
    parts++;
    EXPECT_EQ(line.rfind("[bridle] > 0 " + std::to_string(parts) + "/2 ", 0), 0U) << line;
    digits += line.size() - line.rfind(' ') - 1;
    EXPECT_LE(line.size() - line.rfind(' ') - 1, 256U);
  }
  EXPECT_EQ(parts, 2U);
  EXPECT_EQ(digits, 510U);
}

TEST(Trace, EveryLineIsFlushedAsItIsWritten) {
  std::ostringstream out;
  Trace trace(out);
  const auto message = bytes("aabbccdd");
  trace.message('>', 0, message.data(), message.size());
  EXPECT_EQ(out.str(), "[bridle] > 0 aabbccdd\n");  // an ostringstream shows only what was written to it
}

}  // namespace
