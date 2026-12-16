/// @file loader_link_test.cpp
/// @brief The loader on a link: framing, the message counter, one reply at a time, and the start of the application
/// only after its `ack` has left.
/// @ingroup kite_tests

#include "loader/loader.h"
#include "sim/sim_clock.h"
#include "sim/sim_link.h"
#include "support/loader_harness.h"
#include "support/wire.h"

#include <gtest/gtest.h>

namespace {

using namespace kite;
using bridle::MsgType;
using test::TestImage;

/// A loader over a simulated link and flash, and a host that talks to it.
class LoaderLinkTest : public ::testing::Test {
 protected:
  LoaderLinkTest() : flash(test::TestLayout::STATE_ORIGIN, 1 + test::TestLayout::APP_PAGES) {
    core.emplace(test::LoaderHarness::identity(), test::TestLayout::layout(), flash, bridle::ResetCause::POWER_ON);
    loader.emplace(*core, link);
    loader->start();
  }

  /// Puts the frame of a command on the link as the host would.
  void host_sends(MsgType type, uint8_t seq, const std::vector<uint8_t> &body = {}) {
    uint8_t wire[codec::MAX_WIRE];
    const size_t n = codec::encode_frame(static_cast<uint8_t>(type), seq, body.data(), body.size(), wire, sizeof(wire));
    link.inject(std::vector<uint8_t>(wire, wire + n));
  }

  /// Runs the loader and returns the messages the host received since the last call.
  std::vector<std::vector<uint8_t>> host_receives() {
    loader->poll();
    std::vector<std::vector<uint8_t>> messages;
    for (const sim::SimLink::Chunk &chunk : link.take_output()) {
      for (const uint8_t byte : chunk.bytes) {
        if (deframer.feed(byte) == codec::Deframer::Result::MESSAGE)
          messages.emplace_back(deframer.decoded(), deframer.decoded() + deframer.decoded_len());
      }
    }
    return messages;
  }

  sim::SimClock clock;
  sim::SimLink link{clock};
  sim::SimFlash flash;
  std::optional<loader::LoaderCore> core;
  std::optional<loader::Loader> loader;
  codec::Deframer deframer;
};

TEST_F(LoaderLinkTest, TheBootReadyIsTheFirstMessageWithCounterZero) {
  const auto messages = host_receives();
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0][0], static_cast<uint8_t>(MsgType::READY));
  EXPECT_EQ(messages[0][1], 0);
}

TEST_F(LoaderLinkTest, EveryFrameItWritesStartsWithADelimiterTheBootReadyIncluded) {
  std::vector<uint8_t> stream;
  const auto collect = [&] {
    loader->poll();
    for (const sim::SimLink::Chunk &chunk : link.take_output())
      stream.insert(stream.end(), chunk.bytes.begin(), chunk.bytes.end());
  };
  collect();
  ASSERT_EQ(stream.front(), 0x00) << "the boot ready starts with a delimiter";
  for (uint8_t seq = 1; seq <= 3; seq++) {
    host_sends(MsgType::HELLO, seq);
    collect();
  }
  host_sends(MsgType::FW_END, 4);  // refused with an error: a reply of another kind
  collect();
  EXPECT_EQ(test::leading_delimiters(stream), std::vector<size_t>(5, 1U)) << "the boot ready and four replies";
}

TEST_F(LoaderLinkTest, EveryMessageWrittenCountsUpFromZero) {
  host_receives();
  for (uint8_t i = 1; i <= 3; i++) {
    host_sends(MsgType::HELLO, 40 + i);
    const auto messages = host_receives();
    ASSERT_EQ(messages.size(), 1U);
    EXPECT_EQ(messages[0][0], static_cast<uint8_t>(MsgType::READY));
    EXPECT_EQ(messages[0][1], i) << "message counter";
    EXPECT_EQ(messages[0][2], 40 + i) << "cmd_seq";
  }
}

TEST_F(LoaderLinkTest, AFrameThatFailsItsCheckIsDroppedWithoutAReply) {
  host_receives();
  uint8_t wire[codec::MAX_WIRE];
  const size_t n = codec::encode_frame(static_cast<uint8_t>(MsgType::HELLO), 5, nullptr, 0, wire, sizeof(wire));
  wire[1] ^= 0x01;  // a corrupted byte: the CRC no longer matches
  link.inject(std::vector<uint8_t>(wire, wire + n));
  EXPECT_TRUE(host_receives().empty());
  host_sends(MsgType::HELLO, 6);  // the next frame is taken as if nothing had happened
  EXPECT_EQ(host_receives().size(), 1U);
}

TEST_F(LoaderLinkTest, AMessageThatIsNotACommandGetsNoReply) {
  host_receives();
  host_sends(MsgType::ACK, 9, {1});
  EXPECT_TRUE(host_receives().empty());
}

TEST_F(LoaderLinkTest, ACommandWaitsWhileTheReplyBeforeItIsStillStaged) {
  // The host is not draining and the buffer takes nothing: the loader keeps its reply and takes no further command,
  // so nothing is lost and nothing is answered out of order.
  link.set_capacity(0);
  link.set_hold(true);
  host_sends(MsgType::HELLO, 1);
  host_sends(MsgType::HELLO, 2);
  loader->poll();  // the boot ready is still staged, so neither command is answered yet
  link.set_hold(false);
  std::vector<uint8_t> seqs;
  for (int pass = 0; pass < 5; pass++) {
    for (const auto &message : host_receives())
      seqs.push_back(message[2]);
  }
  // The boot ready (cmd_seq 0), then the two replies in the order of their commands.
  EXPECT_EQ(seqs, (std::vector<uint8_t>{0, 1, 2}));
}

TEST_F(LoaderLinkTest, TheApplicationStartsOnlyAfterTheAckOfFwEndHasLeft) {
  const TestImage image = TestImage::of(100);
  host_sends(MsgType::FW_BEGIN, 1, image.header());
  std::vector<uint8_t> chunk(4 + 100, 0);
  std::memcpy(&chunk[4], image.body.data(), 100);
  host_sends(MsgType::FW_DATA, 2, chunk);
  host_receives();
  link.set_capacity(0);
  link.set_hold(true);  // the ack cannot leave
  host_sends(MsgType::FW_END, 3);
  loader->poll();
  EXPECT_FALSE(loader->start_application_due());
  link.set_hold(false);
  const auto messages = host_receives();
  ASSERT_FALSE(messages.empty());
  EXPECT_EQ(messages.back()[0], static_cast<uint8_t>(MsgType::ACK));
  EXPECT_TRUE(loader->start_application_due());
}

TEST_F(LoaderLinkTest, NoCommandIsTakenOnceTheApplicationIsToStart) {
  const TestImage image = TestImage::of(100);
  host_sends(MsgType::FW_BEGIN, 1, image.header());
  std::vector<uint8_t> chunk(4 + 100, 0);
  std::memcpy(&chunk[4], image.body.data(), 100);
  host_sends(MsgType::FW_DATA, 2, chunk);
  host_sends(MsgType::FW_END, 3);
  host_receives();
  ASSERT_TRUE(loader->start_application_due());
  host_sends(MsgType::HELLO, 4);
  EXPECT_TRUE(host_receives().empty());
}

TEST_F(LoaderLinkTest, ALoaderExitWithoutAnApplicationDoesNotStartOne) {
  host_receives();
  host_sends(MsgType::LOADER_EXIT, 1);
  const auto messages = host_receives();
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0][0], static_cast<uint8_t>(MsgType::ERROR));
  EXPECT_FALSE(loader->start_application_due());
}

}  // namespace
