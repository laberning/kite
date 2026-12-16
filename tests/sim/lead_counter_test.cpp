/// @file lead_counter_test.cpp
/// @brief `sim/lead_counter.h`: the delimiters in front of each frame of a stream, as the control channel reports them.
/// @ingroup kite_tests

#include "sim/lead_counter.h"

#include <gtest/gtest.h>

#include <vector>

namespace {

using kite::sim::LeadCounter;

/// The count each frame of @p stream gets; a frame is a run of non-zero bytes.
std::vector<size_t> leads(const std::vector<uint8_t> &stream) {
  std::vector<size_t> out;
  LeadCounter counter;
  bool in_frame = false;
  for (uint8_t byte : stream) {
    counter.feed(byte);
    if (byte != 0 && !in_frame)
      out.push_back(counter.lead());
    in_frame = byte != 0;
  }
  return out;
}

TEST(LeadCounter, ASenderThatFollowsTheSpecWritesOneDelimiterInFrontOfEveryFrame) {
  EXPECT_EQ(leads({0, 7, 8, 0, 0, 9, 0}), (std::vector<size_t>{1, 1}));
}

TEST(LeadCounter, AFrameThatFollowsAnotherWithoutADelimiterOfItsOwnCountsZero) {
  EXPECT_EQ(leads({7, 8, 0, 9, 0}), (std::vector<size_t>{0, 0}));
  EXPECT_EQ(leads({0, 7, 0, 9, 0}), (std::vector<size_t>{1, 0})) << "only the first frame has one";
}

TEST(LeadCounter, ExtraDelimitersAreCounted) {
  EXPECT_EQ(leads({0, 0, 7, 0, 0, 0, 9, 0}), (std::vector<size_t>{2, 2}));
}

TEST(LeadCounter, ACountSurvivesTheStreamArrivingInPieces) {
  LeadCounter counter;
  for (uint8_t byte : {0, 7, 0})
    counter.feed(byte);
  counter.feed(0);
  counter.feed(9);
  EXPECT_EQ(counter.lead(), 1U);
}

}  // namespace
