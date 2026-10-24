/// @file scan_test.cpp
/// @brief `core/scan.h`: the dwell sequence and its wrap, a hop that waits for an arriving frame,
/// the hold that starts at a frame's end and restarts with each frame, and ending a scan.
/// @ingroup kite_tests

#include "core/scan.h"

#include "support/fake_hal.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::core;
using namespace kite::test;
namespace codec = kite::codec;

constexpr uint32_t F0 = 2425000000U;
constexpr uint32_t F1 = 2450000000U;
constexpr uint32_t F2 = 2475000000U;

/// A scan on the fake platform with a listener that records hops and says whether a frame arrives.
class ScanTest : public ::testing::Test, public Scan::Listener {
 public:
  FakePlatform platform;
  TimerQueue timers{platform};
  Scan scan{timers, platform, *this};
  std::vector<uint32_t> hops;  ///< Every scan_hop() in order.
  bool arriving{false};        ///< What frame_arriving() answers.

  [[nodiscard]] bool frame_arriving() const override { return arriving; }
  void scan_hop(uint32_t freq_hz) override { hops.push_back(freq_hz); }

  /// Configures and begins the io scan (spec vector `rx_scan_io_idle`: three channels, 1 ms dwell)
  /// with @p hold_us. @return the first frequency.
  uint32_t begin(uint16_t hold_us = 2500, std::vector<uint32_t> freqs = {F0, F1, F2}, uint16_t dwell_us = 1000) {
    std::vector<uint8_t> bytes;
    for (uint32_t f : freqs) {
      for (int i = 0; i < 4; i++)
        bytes.push_back(static_cast<uint8_t>(f >> (8 * i)));
    }
    codec::RxScan command;
    command.radio = 0;
    command.dwell_us = dwell_us;
    command.hold_us = hold_us;
    command.num_freqs = static_cast<uint8_t>(freqs.size());
    command.freqs = bytes.data();
    scan.configure(command);  // copies the list: `bytes` may go
    return scan.begin();
  }
  /// A frame on the current frequency ends now.
  void frame_ends() { scan.on_frame_end(); }
};

TEST_F(ScanTest, BeginStartsOnTheFirstFrequency) {
  platform.now_ = 100;
  EXPECT_EQ(begin(), F0);
  EXPECT_TRUE(scan.running());
  EXPECT_EQ(scan.current_hz(), F0);
  EXPECT_TRUE(hops.empty());
}

TEST_F(ScanTest, HopsEveryDwellAndWrapsAtTheEndOfTheList) {
  begin();
  platform.advance(999);
  EXPECT_TRUE(hops.empty());
  platform.advance(1);
  EXPECT_EQ(hops, std::vector<uint32_t>{F1});
  platform.advance(1000);
  platform.advance(1000);
  platform.advance(1000);
  EXPECT_EQ(hops, (std::vector<uint32_t>{F1, F2, F0, F1}));
  EXPECT_EQ(scan.current_hz(), F1);
}

TEST_F(ScanTest, ASingleFrequencyHopsOntoItself) {
  begin(0, {F1});
  platform.advance(1000);
  EXPECT_EQ(hops, std::vector<uint32_t>{F1});
}

TEST_F(ScanTest, TheDwellIsMeasuredFromBeginNotFromZero) {
  platform.now_ = 5000;
  begin();
  platform.advance_to(5999);
  EXPECT_TRUE(hops.empty());
  platform.advance_to(6000);
  EXPECT_EQ(hops.size(), 1U);
}

TEST_F(ScanTest, TheDwellSurvivesTheClockWrap) {
  platform.now_ = 0xFFFFFF00U;  // the deadline, 1000 µs on, lies past the wrap
  begin();
  platform.advance(999);
  EXPECT_TRUE(hops.empty());
  platform.advance(1);
  EXPECT_EQ(hops.size(), 1U);
}

// === A frame arriving ===

TEST_F(ScanTest, AHopThatFallsDueDuringAFrameWaitsForItsEnd) {
  begin(0);
  platform.advance(500);
  arriving = true;
  platform.advance(1500);  // the dwell expired at 1000, the frame is still arriving
  EXPECT_TRUE(hops.empty());
  arriving = false;
  frame_ends();  // at 2000, no hold
  platform.advance(0);
  EXPECT_EQ(hops, std::vector<uint32_t>{F1});
}

TEST_F(ScanTest, AHopThatWaitedForAFrameGivesWayToItsHold) {
  begin(2500);
  arriving = true;
  platform.advance(1200);  // dwell expired during the frame
  arriving = false;
  frame_ends();  // the frame ends at 1200: hold until 3700
  platform.advance_to(3699);
  EXPECT_TRUE(hops.empty());
  platform.advance_to(3700);
  EXPECT_EQ(hops, std::vector<uint32_t>{F1});
}

// === The hold ===

TEST_F(ScanTest, TheHoldStartsAtTheFrameEndAndKeepsTheFrequency) {
  begin(2500);
  platform.advance(500);
  frame_ends();  // hold until 3000, past the dwell deadline of 1000
  platform.advance_to(2999);
  EXPECT_TRUE(hops.empty());
  platform.advance_to(3000);
  EXPECT_EQ(hops, std::vector<uint32_t>{F1});  // scanning resumes with the next frequency
}

TEST_F(ScanTest, TheNextDwellRunsFromTheHopAfterAHold) {
  begin(2500);
  platform.advance(500);
  frame_ends();
  platform.advance_to(3000);  // hop to F1
  platform.advance_to(3999);
  EXPECT_EQ(hops.size(), 1U);
  platform.advance_to(4000);
  EXPECT_EQ(hops, (std::vector<uint32_t>{F1, F2}));
}

TEST_F(ScanTest, EachFrameRestartsTheHold) {
  begin(2500);
  platform.advance(500);
  frame_ends();  // hold until 3000
  platform.advance_to(2000);
  frame_ends();  // hold until 4500
  platform.advance_to(4499);
  EXPECT_TRUE(hops.empty());
  platform.advance_to(4500);
  EXPECT_EQ(hops, std::vector<uint32_t>{F1});
}

TEST_F(ScanTest, AHoldThatEndsBeforeTheDwellChangesNothing) {
  begin(100);
  platform.advance(500);
  frame_ends();  // hold until 600, dwell until 1000
  platform.advance_to(999);
  EXPECT_TRUE(hops.empty());
  platform.advance_to(1000);
  EXPECT_EQ(hops.size(), 1U);
}

TEST_F(ScanTest, WithoutAHoldAFrameChangesNothing) {
  begin(0);
  platform.advance(500);
  frame_ends();
  platform.advance_to(1000);
  EXPECT_EQ(hops, std::vector<uint32_t>{F1});
}

TEST_F(ScanTest, AHoldIsMeasuredAcrossTheClockWrap) {
  platform.now_ = 0xFFFFF000U;
  begin(2500);
  platform.advance(500);
  frame_ends();  // hold until 0xFFFFF000 + 3000, past the wrap
  platform.advance(2499);
  EXPECT_TRUE(hops.empty());
  platform.advance(1);
  EXPECT_EQ(hops.size(), 1U);
}

// === Ending and restarting ===

TEST_F(ScanTest, EndStopsTheHopsAndTheTimer) {
  begin();
  scan.end();
  EXPECT_FALSE(scan.running());
  platform.advance(10000);
  EXPECT_TRUE(hops.empty());
  EXPECT_FALSE(platform.armed_);
}

TEST_F(ScanTest, EndDuringAWaitingHopLeavesNothingBehind) {
  begin(0);
  arriving = true;
  platform.advance(1500);
  scan.end();
  arriving = false;
  platform.advance(10000);
  EXPECT_TRUE(hops.empty());
}

TEST_F(ScanTest, ConfigureEndsARunningScanAndBeginUsesTheNewList) {
  begin();
  platform.advance(1000);
  EXPECT_EQ(hops.size(), 1U);
  EXPECT_EQ(begin(0, {F2, F0}, 400), F2);
  platform.advance(400);
  EXPECT_EQ(hops, (std::vector<uint32_t>{F1, F0}));
}

TEST_F(ScanTest, AShortDwellHopsThatOften) {
  begin(0, {F0, F1}, 200);
  platform.advance(1000);
  EXPECT_EQ(hops.size(), 5U);
}

}  // namespace
