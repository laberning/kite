/// @file rssi_probe_test.cpp
/// @brief `core/rssi_probe.h`: the times it reports for a `get_rssi`, across the `t_us` wrap, and that a core built
/// without the measurement logs nothing.
/// @ingroup kite_tests

#include "core/rssi_probe.h"

#include "core/kite_core.h"
#include "support/fake_hal.h"

#include <gtest/gtest.h>

#include <string>

namespace {

using namespace kite::core;
using namespace kite::test;

TEST(RssiProbe, ReportsTheSpansFromThePassThatTookTheCommandAndFromThePassBefore) {
  RssiProbe probe;
  char line[RssiProbe::LINE_MAX + 1];
  probe.pass_started(1000);
  probe.pass_started(1800);  // the pass that reads the command
  probe.command_taken();
  probe.pass_started(2600);  // a later pass: not the command's
  probe.reply_queued(2900);
  ASSERT_TRUE(probe.take_line(line, sizeof(line)));
  EXPECT_EQ(std::string(line), "rssi t=2900 pass=1100 prev=1900");
  EXPECT_FALSE(probe.take_line(line, sizeof(line))) << "one line per reading";
}

TEST(RssiProbe, SurvivesTheWrapOfTheMicrosecondClock) {
  RssiProbe probe;
  char line[RssiProbe::LINE_MAX + 1];
  probe.pass_started(0xFFFFFF00U);
  probe.pass_started(0xFFFFFFF0U);
  probe.command_taken();
  probe.reply_queued(0x00000100U);
  ASSERT_TRUE(probe.take_line(line, sizeof(line)));
  EXPECT_EQ(std::string(line), "rssi t=256 pass=272 prev=512");
}

TEST(RssiProbe, ALineLongerThanTheLogTextIsNotPossible) {
  RssiProbe probe;
  char line[RssiProbe::LINE_MAX + 1];
  probe.pass_started(0);
  probe.pass_started(0xFFFFFFFFU);
  probe.command_taken();
  probe.reply_queued(0xFFFFFFFEU);
  ASSERT_TRUE(probe.take_line(line, sizeof(line)));
  EXPECT_LE(std::string(line).size(), RssiProbe::LINE_MAX);
}

TEST(RssiProbe, AReplyWithoutACommandReportsNothing) {
  RssiProbe probe;
  char line[RssiProbe::LINE_MAX + 1];
  probe.reply_queued(5);
  EXPECT_FALSE(probe.take_line(line, sizeof(line)));
}

/// A core with one radio, receiving, with `log` enabled.
class ProbeCoreTest : public ::testing::Test {
 public:
  ProbeCoreTest() : core(DeviceInfo{"0.0.0-test", "test-board", ::bridle::ChipId::NRF52840, 0}, platform) {
    core.add_radio(chip);
    core.add_link(link);
    core.set_profile(0, ::bridle::PhyProfile::IEEE802154_OQPSK_250K);
    core.set_sfd(0, 0x56);
    core.set_event_mask(::bridle::event_mask::LOG);
    core.rx_on(0, 2450000000U, false);
  }
  FakePlatform platform;
  FakeRadio chip;
  FakeLink link;
  KiteCore core;
};

TEST_F(ProbeCoreTest, ACoreLogsAReadingExactlyWhenTheBuildMeasures) {
  core.poll();
  platform.advance(100);
  core.poll();
  core.request_rssi(0, 3);
  platform.advance(50);
  chip.answer_rssi();  // the reply is queued 50 µs after the pass
  core.poll();
  std::string text;
  QueuedEvent e;
  while (core.queue().pop(e)) {
    if (e.msg_type == static_cast<uint8_t>(::bridle::MsgType::LOG))
      text.assign(reinterpret_cast<const char *>(e.body) + 1, e.len - 1);
  }
  if (RssiProbe::ENABLED)
    EXPECT_NE(text.find("rssi t="), std::string::npos) << text;
  else
    EXPECT_TRUE(text.empty()) << "a release build reports nothing: " << text;
}

}  // namespace
