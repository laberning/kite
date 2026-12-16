/// @file host_link_test.cpp
/// @brief `core/host_link.h`: host-link selection (spec §2.1), `link_in_use`, the message counter
/// (spec §2.2), backpressure, partial writes and invalid-frame counting.
/// @ingroup kite_tests

#include "core/host_link.h"

#include "support/fake_hal.h"
#include "support/vectors.h"
#include "support/wire.h"

#include <gtest/gtest.h>

#include <algorithm>

namespace {

using namespace kite::core;
using namespace kite::test;
namespace codec = kite::codec;
using ::bridle::ErrorCode;
using ::bridle::MsgType;

constexpr uint8_t ERROR = static_cast<uint8_t>(MsgType::ERROR);
constexpr uint8_t READY = static_cast<uint8_t>(MsgType::READY);
constexpr uint8_t HELLO = static_cast<uint8_t>(MsgType::HELLO);
constexpr uint8_t RX = static_cast<uint8_t>(MsgType::RX_FRAME);

/// Records the commands it is given, and answers each with @c replies `error` replies.
class Recorder : public CommandHandler {
 public:
  explicit Recorder(EventQueue &queue, FakePlatform &platform) : queue_(queue), platform_(platform) {}
  void handle_command(const codec::Message &m, bool loader_served) override {
    loader_served_.push_back(loader_served);
    seqs.push_back(m.seq);
    types.push_back(m.msg_type);
    depth_at_call = platform_.critical_depth_;
    for (int i = 0; i < replies; i++) {
      const uint8_t body[4] = {m.seq, 0, 0, 0};
      queue_.push_reply(ERROR, body, sizeof(body));
    }
  }
  void reset_protocol_state(bool takeover) override { resets.push_back(takeover); }
  [[nodiscard]] bool ready_for_command() const override { return ready; }
  bool ready{true};           ///< What ready_for_command() answers: false while a command of the handler is unanswered.
  std::vector<bool> resets;   ///< The `takeover` argument of every reset_protocol_state() call.
  std::vector<uint8_t> seqs;  ///< `seq` of every command handled.
  std::vector<uint8_t> types;        ///< `msg_type` of every command handled.
  std::vector<bool> loader_served_;  ///< The `loader_served` argument of every command handled.
  uint32_t depth_at_call{0};         ///< Critical-section depth during the last call.
  int replies{1};                    ///< Replies queued per command.

 private:
  EventQueue &queue_;
  FakePlatform &platform_;
};

/// A boot `ready` of a fixed body, as built for each link: it records which links had their loader served.
class FixedReady : public ReadySource {
 public:
  size_t build_ready(uint8_t /*cmd_seq*/, bool loader_served, uint8_t *out, size_t capacity) override {
    served.push_back(loader_served);
    const size_t n = body.size() < capacity ? body.size() : capacity;
    std::copy(body.begin(), body.begin() + static_cast<std::ptrdiff_t>(n), out);
    // The body ends with the link's `loader_link`, so a test can tell which link a staged `ready` was built for.
    if (n != 0 && marks_link)
      out[n - 1] = loader_served ? 1 : 0;
    return n;
  }
  std::vector<uint8_t> body;  ///< What every link gets.
  bool marks_link{false};     ///< The last byte of the body is replaced by 1 or 0: the link's `loader_served`.
  std::vector<bool> served;   ///< The `loader_served` argument of every build_ready() call, in call order.
};

class HostLinksTest : public ::testing::Test {
 protected:
  /// Stages the boot `ready` with @p body on every link.
  void boot_ready(const uint8_t *body, size_t len) {
    ready_source.body.assign(body, body + len);
    links.send_boot_ready(ready_source);
  }
  FixedReady ready_source;
  Stats stats;
  EventQueue queue{stats};
  FakePlatform platform;
  FakeLink uart, usb;
  HostLinks links{queue, stats, platform};
  Recorder handler{queue, platform};

  void SetUp() override {
    ASSERT_EQ(links.add_link(uart), 0);
    ASSERT_EQ(links.add_link(usb), 1);
  }

  /// One main-loop pass.
  void pass() {
    links.poll_rx(handler);
    links.pump_tx();
  }

  static std::vector<uint8_t> hello(uint8_t seq) { return frame(HELLO, seq); }
};

TEST_F(HostLinksTest, ASecondLinkBeyondTheMaximumIsRefused) {
  FakeLink third;
  EXPECT_EQ(links.add_link(third), HostLinks::NO_LINK);
}

TEST_F(HostLinksTest, EveryFrameItWritesStartsWithADelimiter) {
  const uint8_t body[2] = {0, 0};
  boot_ready(body, sizeof(body));
  uart.to_core_.insert(uart.to_core_.end(), {0x00});  // an empty frame in front of the commands: no frame
  for (uint8_t seq = 1; seq <= 3; seq++) {
    const auto command = hello(seq);
    uart.to_core_.insert(uart.to_core_.end(), command.begin(), command.end());
  }
  for (int i = 0; i < 6; i++)
    pass();
  const auto leads = leading_delimiters(uart.from_core_);
  ASSERT_GE(leads.size(), 2U) << "the boot ready and a reply at least";
  EXPECT_EQ(leads, std::vector<size_t>(leads.size(), 1U));
  EXPECT_EQ(uart.from_core_.front(), 0x00) << "the stream starts with the delimiter of the boot ready";
  EXPECT_EQ(leading_delimiters(usb.from_core_), (std::vector<size_t>{1U})) << "the other link's boot ready too";
}

TEST_F(HostLinksTest, ALeadingDelimiterFromTheHostIsNeitherAnErrorNorACommand) {
  uart.to_core_.push_back(0x00);
  uart.to_core_.push_back(0x00);
  for (int i = 0; i < 3; i++)
    pass();
  EXPECT_EQ(stats.link_err, 0U);
  EXPECT_TRUE(handler.seqs.empty());
  EXPECT_TRUE(uart.from_core_.empty());
}

TEST_F(HostLinksTest, BootReadyGoesToEveryLinkWithCounterZero) {
  const uint8_t body[2] = {0, 0};
  boot_ready(body, sizeof(body));
  links.pump_tx();
  for (FakeLink *link : {&uart, &usb}) {
    const auto messages = read_messages(link->from_core_);
    ASSERT_EQ(messages.size(), 1U);
    EXPECT_EQ(messages[0].msg_type, READY);
    EXPECT_EQ(messages[0].seq, 0);
  }
}

TEST_F(HostLinksTest, EachLinkGetsItsOwnBootReadyBuiltForWhetherItsLoaderIsServed) {
  uart.set_serves_loader(true);  // usb keeps the default: no loader there
  ready_source.marks_link = true;
  const uint8_t body[2] = {7, 0};
  boot_ready(body, sizeof(body));
  links.pump_tx();
  EXPECT_EQ(ready_source.served, (std::vector<bool>{true, false}));  // in link order
  const auto on_uart = read_messages(uart.from_core_);
  const auto on_usb = read_messages(usb.from_core_);
  ASSERT_EQ(on_uart.size(), 1U);
  ASSERT_EQ(on_usb.size(), 1U);
  EXPECT_EQ(on_uart[0].body, (std::vector<uint8_t>{7, 1}));
  EXPECT_EQ(on_usb[0].body, (std::vector<uint8_t>{7, 0}));
}

TEST_F(HostLinksTest, AReopenedLinkGetsAgainTheBootReadyBuiltForItsOwnLink) {
  uart.set_serves_loader(true);
  ready_source.marks_link = true;
  const uint8_t body[2] = {7, 0};
  boot_ready(body, sizeof(body));
  links.pump_tx();
  uart.from_core_.clear();
  usb.from_core_.clear();
  uart.host_opens();
  usb.host_opens();
  links.pump_tx();
  EXPECT_EQ(read_messages(uart.from_core_).at(0).body, (std::vector<uint8_t>{7, 1}));
  EXPECT_EQ(read_messages(usb.from_core_).at(0).body, (std::vector<uint8_t>{7, 0}));
}

TEST_F(HostLinksTest, ACommandIsHandedOverWithWhetherTheLoaderServesTheLinkItCameOn) {
  uart.set_serves_loader(true);
  uart.inject(hello(1));
  pass();
  EXPECT_EQ(handler.loader_served_, (std::vector<bool>{true}));
  usb.host_closes();  // not the host link: nothing released
  uart.host_closes();
  pass();  // the UART's host closed: the claim is free for any hello
  usb.inject(hello(2));
  pass();
  EXPECT_EQ(handler.loader_served_, (std::vector<bool>{true, false}));
}

TEST_F(HostLinksTest, AHostThatOpensALinkAfterTheBootGetsTheBootReadyAgainWithCounterZero) {
  const uint8_t body[2] = {1, 2};
  boot_ready(body, sizeof(body));
  links.pump_tx();
  usb.from_core_.clear();  // the first one was written before anybody listened, and is gone
  usb.host_opens();
  links.pump_tx();
  const auto messages = read_messages(usb.from_core_);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].msg_type, READY);
  EXPECT_EQ(messages[0].seq, 0);
  EXPECT_EQ(messages[0].body, (std::vector<uint8_t>{1, 2}));
}

TEST_F(HostLinksTest, ASecondOpenGivesAnotherBootReadyWhileNoHostHasSpoken) {
  const uint8_t body[2] = {0, 0};
  boot_ready(body, sizeof(body));
  links.pump_tx();
  usb.host_opens();
  links.pump_tx();
  usb.host_opens();
  links.pump_tx();
  const auto messages = read_messages(usb.from_core_);
  ASSERT_EQ(messages.size(), 3U);
  for (const auto &m : messages)
    EXPECT_EQ(m.seq, 0);  // always the first message of the link
}

TEST_F(HostLinksTest, OpeningALinkAfterAHostWasChosenStagesNothing) {
  const uint8_t body[2] = {0, 0};
  boot_ready(body, sizeof(body));
  uart.inject(hello(1));
  pass();  // the UART is the host link
  usb.from_core_.clear();
  usb.host_opens();
  pass();
  EXPECT_TRUE(usb.from_core_.empty());
}

TEST_F(HostLinksTest, ABootReadyThatIsPartlyWrittenIsNotReplaced) {
  const uint8_t body[2] = {0, 0};
  usb.set_write_budget(3);  // the frame goes out in pieces
  boot_ready(body, sizeof(body));
  links.pump_tx();
  const size_t written = usb.from_core_.size();
  ASSERT_GT(written, 0U);
  usb.host_opens();
  usb.unlimited();
  links.pump_tx();
  const auto messages = read_messages(usb.from_core_);
  ASSERT_EQ(messages.size(), 1U);  // the rest of the same frame, not a second one
  EXPECT_EQ(messages[0].seq, 0);
}

TEST_F(HostLinksTest, ALinkThatNeverReportsAnOpenIsNotRestaged) {
  const uint8_t body[2] = {0, 0};
  boot_ready(body, sizeof(body));
  links.pump_tx();
  uart.from_core_.clear();
  links.pump_tx();
  EXPECT_TRUE(uart.from_core_.empty());
}

TEST_F(HostLinksTest, TheLinksAreNotDrainedWhileATransmitterHoldsBytes) {
  EXPECT_TRUE(links.drained());
  uart.set_tx_busy(true);
  EXPECT_FALSE(links.drained()) << "the bytes left write() but not the transmitter";
  uart.set_tx_busy(false);
  EXPECT_TRUE(links.drained());
  usb.set_tx_busy(true);
  EXPECT_FALSE(links.drained()) << "every link counts, the host link or not";
}

TEST_F(HostLinksTest, NoHostLinkBeforeTheFirstValidCommand) {
  EXPECT_EQ(links.host_link(), HostLinks::NO_LINK);
  pass();
  EXPECT_EQ(links.host_link(), HostLinks::NO_LINK);
}

TEST_F(HostLinksTest, TheFirstValidCommandChoosesTheHostLink) {
  usb.inject(hello(5));
  pass();
  EXPECT_EQ(links.host_link(), 1);
  EXPECT_EQ(handler.seqs, (std::vector<uint8_t>{5}));
}

TEST_F(HostLinksTest, RepliesGoOnlyToTheHostLink) {
  uart.inject(hello(3));
  pass();
  ASSERT_EQ(read_messages(uart.from_core_).size(), 1U);
  EXPECT_TRUE(usb.from_core_.empty());
}

TEST_F(HostLinksTest, ACommandOnTheOtherLinkGetsLinkInUseThere) {
  uart.inject(hello(1));
  pass();
  usb.inject(hello(9));
  pass();
  EXPECT_EQ(handler.seqs, (std::vector<uint8_t>{1}));  // the USB command never reached the handler
  const auto messages = read_messages(usb.from_core_);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].msg_type, ERROR);
  codec::Error error;
  ASSERT_TRUE(decode_body(messages[0], error));
  EXPECT_EQ(error.cmd_seq, 9);
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::LINK_IN_USE));
}

TEST_F(HostLinksTest, LinkInUseWorksInBothDirections) {
  usb.inject(hello(1));
  pass();
  uart.inject(hello(2));
  pass();
  codec::Error error;
  const auto messages = read_messages(uart.from_core_);
  ASSERT_EQ(messages.size(), 1U);
  ASSERT_TRUE(decode_body(messages[0], error));
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::LINK_IN_USE));
  EXPECT_EQ(error.cmd_seq, 2);
}

TEST_F(HostLinksTest, TheOtherLinkGetsNoEvents) {
  uart.inject(hello(1));
  pass();
  uint8_t id = 1;
  queue.push_event(RX, &id, 1);
  pass();
  usb.from_core_.clear();
  queue.push_event(RX, &id, 1);
  pass();
  EXPECT_TRUE(usb.from_core_.empty());
}

TEST_F(HostLinksTest, TheEventCounterStartsAtZeroAndWrapsAt256) {
  const uint8_t ready_body[1] = {0};
  boot_ready(ready_body, 1);
  uart.inject(hello(1));
  handler.replies = 0;
  pass();
  for (int i = 0; i < 300; i++) {
    uint8_t id = static_cast<uint8_t>(i);
    queue.push_event(RX, &id, 1);
    pass();  // one event per pass keeps the queue from overflowing
  }
  const auto messages = read_messages(uart.from_core_);
  ASSERT_EQ(messages.size(), 301U);
  for (size_t i = 0; i < messages.size(); i++)
    EXPECT_EQ(messages[i].seq, static_cast<uint8_t>(i)) << "message " << i;
  EXPECT_EQ(messages[0].msg_type, READY);
  EXPECT_EQ(messages[256].seq, 0);  // wrapped 255 -> 0
}

TEST_F(HostLinksTest, ADroppedEventLeavesNoGapInTheCounter) {
  uart.inject(hello(1));
  handler.replies = 0;
  pass();
  uint8_t id = 0;
  for (size_t i = 0; i < EVENT_CAPACITY; i++)
    queue.push_event(RX, &id, 1);
  queue.push_event(static_cast<uint8_t>(MsgType::LOG), &id, 1);  // dropped: the queue is full
  pass();
  const auto messages = read_messages(uart.from_core_);
  for (size_t i = 0; i < messages.size(); i++)
    EXPECT_EQ(messages[i].seq, static_cast<uint8_t>(i));
}

TEST_F(HostLinksTest, AnInvalidFrameIsCountedAndChoosesNoLink) {
  std::vector<uint8_t> bad = hello(4);
  bad[2] ^= 0x55;  // corrupt the CRC region
  uart.inject(bad);
  pass();
  EXPECT_EQ(stats.link_err, 1U);
  EXPECT_EQ(links.host_link(), HostLinks::NO_LINK);
  EXPECT_TRUE(handler.seqs.empty());
  usb.inject(hello(6));
  pass();
  EXPECT_EQ(links.host_link(), 1);  // the invalid frame did not claim the UART
}

TEST_F(HostLinksTest, InputALinkLostIsCountedOncePerReportOnAnyLink) {
  uart.lose_input(5);
  pass();
  EXPECT_EQ(stats.link_err, 1U) << "a run of lost bytes counts once, however many bytes it took";
  pass();
  EXPECT_EQ(stats.link_err, 1U) << "a report is taken once";
  usb.lose_input(1);
  pass();
  EXPECT_EQ(stats.link_err, 2U) << "the other link's loss counts as well";
  EXPECT_EQ(links.host_link(), HostLinks::NO_LINK) << "a loss selects no link";
}

TEST_F(HostLinksTest, InvalidFramesOnTheOtherLinkAreCountedToo) {
  uart.inject(hello(1));
  pass();
  usb.inject({0x03, 0x11, 0x22, 0x00, 0x05, 0x01, 0x00});
  pass();
  EXPECT_GE(stats.link_err, 1U);
  EXPECT_TRUE(usb.from_core_.empty());  // dropped without a reply
}

TEST_F(HostLinksTest, EveryInvalidSpecVectorIsCountedAndNeverReachesTheHandler) {
  size_t invalid = 0;
  for (const ::bridle::Vector &v : ::bridle::VECTORS) {
    if (v.valid)
      continue;
    invalid++;
    std::vector<uint8_t> wire(v.wire, v.wire + v.wire_len);
    if (wire.back() != 0x00)
      wire.push_back(0x00);  // a truncated vector lacks its delimiter; end it so it is judged
    uart.inject(wire);
  }
  pass();
  EXPECT_EQ(stats.link_err, invalid);
  EXPECT_TRUE(handler.seqs.empty());
  EXPECT_EQ(links.host_link(), HostLinks::NO_LINK);
}

TEST_F(HostLinksTest, AFrameArrivingOneByteAtATimeIsAssembled) {
  const std::vector<uint8_t> wire = hello(7);
  for (uint8_t byte : wire) {
    uart.inject({byte});
    pass();
  }
  EXPECT_EQ(handler.seqs, (std::vector<uint8_t>{7}));
}

TEST_F(HostLinksTest, SeveralCommandsInOneReadAreAllHandled) {
  handler.replies = 0;
  std::vector<uint8_t> stream;
  for (uint8_t seq = 1; seq <= 5; seq++) {
    const auto f = hello(seq);
    stream.insert(stream.end(), f.begin(), f.end());
  }
  uart.inject(stream);
  pass();
  EXPECT_EQ(handler.seqs, (std::vector<uint8_t>{1, 2, 3, 4, 5}));
}

TEST_F(HostLinksTest, TheHandlerIsCalledOutsideACriticalSectionAndTakesItsOwn) {
  uart.inject(hello(1));
  pass();
  EXPECT_EQ(handler.depth_at_call, 0U);
  EXPECT_EQ(platform.critical_depth_, 0U);
  EXPECT_TRUE(platform.exits_in_order_);
}

TEST_F(HostLinksTest, ALinkAcceptingThreeBytesAtATimeStillGetsWholeFramesInOrder) {
  uart.inject(hello(1));
  handler.replies = 0;
  pass();
  for (uint8_t i = 0; i < 6; i++) {
    uint8_t body[20];
    for (uint8_t j = 0; j < sizeof(body); j++)
      body[j] = i;
    queue.push_event(RX, body, sizeof(body));
  }
  for (int guard = 0; guard < 1000; guard++) {
    uart.set_write_budget(3);
    links.pump_tx();
    if (queue.size() == 0 && read_messages(uart.from_core_).size() == 6)
      break;
  }
  const auto messages = read_messages(uart.from_core_);
  ASSERT_EQ(messages.size(), 6U);
  for (uint8_t i = 0; i < 6; i++) {
    EXPECT_EQ(messages[i].seq, i);
    EXPECT_EQ(messages[i].body, std::vector<uint8_t>(20, i));
  }
}

TEST_F(HostLinksTest, ACommandWaitsWhileTheQueueCannotHoldItsReply) {
  uart.inject(hello(1));
  pass();                    // host link chosen
  uart.set_write_budget(0);  // the host stops reading
  handler.replies = 0;
  uint8_t id = 0;
  while (queue.accepting_commands())
    queue.push_reply(ERROR, &id, 1);
  const size_t handled = handler.seqs.size();
  uart.inject(hello(2));
  pass();
  EXPECT_EQ(handler.seqs.size(), handled);  // stalled in the link, not dropped
  QueuedEvent e;
  {
    queue.pop(e);
    queue.pop(e);
  }
  pass();
  EXPECT_EQ(handler.seqs.size(), handled + 1);
}

TEST_F(HostLinksTest, ACommandWaitsWhileTheHandlerIsNotReadyForOne) {
  uart.inject(hello(1));
  pass();                 // host link chosen
  handler.ready = false;  // an earlier command still waits for its answer (a get_rssi for its reading)
  const size_t handled = handler.seqs.size();
  uart.inject(hello(2));
  pass();
  pass();
  EXPECT_EQ(handler.seqs.size(), handled);  // held in the link, so no reply can overtake the open one
  handler.ready = true;
  pass();
  ASSERT_EQ(handler.seqs.size(), handled + 1);
  EXPECT_EQ(handler.seqs.back(), 2);
}

TEST_F(HostLinksTest, NoReplyIsLostWhileTheHostDoesNotRead) {
  uart.inject(hello(1));
  pass();
  uart.set_write_budget(0);
  handler.replies = 1;
  for (uint8_t seq = 2; seq < 100; seq++)
    uart.inject(hello(seq));
  for (int i = 0; i < 20; i++)
    pass();
  // Every command that was handled has its reply queued or written; the rest wait in the link.
  const size_t handled = handler.seqs.size();
  EXPECT_LT(handled, 99U);
  uart.unlimited();
  for (int i = 0; i < 200; i++)
    pass();
  EXPECT_EQ(handler.seqs.size(), 99U);
  EXPECT_EQ(read_messages(uart.from_core_).size(), 99U);
}

TEST_F(HostLinksTest, LinkInUseWaitsForAStagedFrameToLeave) {
  const uint8_t body[1] = {0};
  uart.set_write_budget(0);
  usb.set_write_budget(0);
  boot_ready(body, 1);  // staged on both, not yet accepted
  uart.inject(hello(1));
  handler.replies = 0;
  pass();  // uart becomes the host link
  usb.inject(hello(8));
  pass();
  EXPECT_TRUE(usb.from_core_.empty());  // ready still staged, the answer cannot be staged yet
  usb.unlimited();
  pass();
  pass();
  const auto messages = read_messages(usb.from_core_);
  ASSERT_EQ(messages.size(), 2U);
  EXPECT_EQ(messages[0].msg_type, READY);
  EXPECT_EQ(messages[1].msg_type, ERROR);
  EXPECT_EQ(messages[1].seq, 1);
}

// === Release, expiry and takeover (spec §2.1) ===

constexpr uint32_t EXPIRY = HostLinks::CLAIM_EXPIRY_MS;

TEST_F(HostLinksTest, ClosingTheHostLinkReleasesTheClaimAndResetsTheProtocolState) {
  usb.inject(hello(1));
  pass();
  ASSERT_EQ(links.host_link(), 1);
  usb.host_closes();
  pass();
  EXPECT_EQ(links.host_link(), HostLinks::NO_LINK);
  EXPECT_EQ(handler.resets, (std::vector<bool>{false})) << "the radios idle at once, no takeover yet";
}

TEST_F(HostLinksTest, ClosingALinkThatIsNotTheHostLinkChangesNothing) {
  uart.inject(hello(1));
  pass();
  usb.host_closes();
  pass();
  EXPECT_EQ(links.host_link(), 0);
  EXPECT_TRUE(handler.resets.empty());
}

TEST_F(HostLinksTest, AfterAReleaseOnlyAHelloTakesTheClaim) {
  usb.inject(hello(1));
  pass();
  usb.host_closes();
  pass();
  uart.inject(frame(static_cast<uint8_t>(MsgType::GET_STATS), 7, {0}));
  pass();
  EXPECT_EQ(links.host_link(), HostLinks::NO_LINK) << "a command other than hello takes nothing";
  const auto refused = read_messages(uart.from_core_);
  ASSERT_EQ(refused.size(), 1U);
  codec::Error error;
  ASSERT_TRUE(decode_body(refused[0], error));
  EXPECT_EQ(error.code, static_cast<uint8_t>(ErrorCode::LINK_IN_USE));
  uart.inject(hello(8));
  pass();
  EXPECT_EQ(links.host_link(), 0);
  EXPECT_EQ(handler.resets, (std::vector<bool>{false, true}));
}

TEST_F(HostLinksTest, TheReopenedUsbPortTakesTheReleasedClaimWithAHello) {
  usb.inject(hello(1));
  pass();
  usb.host_closes();
  pass();
  usb.host_opens();
  pass();
  EXPECT_EQ(links.host_link(), HostLinks::NO_LINK);
  usb.inject(hello(2));
  pass();
  EXPECT_EQ(links.host_link(), 1);
}

TEST_F(HostLinksTest, AReleasedClaimIsNotOfferedTheBootReadyAgainOnAReopen) {
  const uint8_t body[2] = {0, 0};
  boot_ready(body, sizeof(body));
  links.pump_tx();
  usb.inject(hello(1));
  pass();
  usb.host_closes();
  pass();
  usb.from_core_.clear();
  usb.host_opens();
  pass();
  EXPECT_TRUE(usb.from_core_.empty());
}

TEST_F(HostLinksTest, TheClaimExpiresAtSixtySecondsOfSilence) {
  platform.uptime_ms_ = 1000;
  uart.inject(hello(1));
  pass();
  platform.uptime_ms_ = 1000 + EXPIRY - 1;
  pass();
  EXPECT_FALSE(links.host_expired());
  usb.inject(hello(2));
  pass();
  EXPECT_EQ(links.host_link(), 0) << "one ms before the expiry a hello on the other link is refused";
  platform.uptime_ms_ = 1000 + EXPIRY;
  pass();
  EXPECT_TRUE(links.host_expired());
}

TEST_F(HostLinksTest, AfterTheExpiryACommandOtherThanHelloIsRefusedOnTheOtherLink) {
  uart.inject(hello(1));
  pass();
  platform.uptime_ms_ = EXPIRY + 1;
  usb.inject(frame(static_cast<uint8_t>(MsgType::GET_STATS), 3, {0}));
  pass();
  EXPECT_EQ(links.host_link(), 0);
  EXPECT_EQ(handler.seqs, (std::vector<uint8_t>{1}));
  const auto messages = read_messages(usb.from_core_);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].msg_type, ERROR);
}

TEST_F(HostLinksTest, AHelloOnTheOtherLinkTakesAnExpiredClaimAndRestartsItsCounter) {
  const uint8_t ready_body[1] = {0};
  boot_ready(ready_body, 1);
  uart.inject(hello(1));
  pass();
  usb.from_core_.clear();
  platform.uptime_ms_ = EXPIRY;
  usb.inject(hello(9));
  pass();
  EXPECT_EQ(links.host_link(), 1);
  EXPECT_EQ(handler.resets, (std::vector<bool>{true}));
  EXPECT_EQ(handler.seqs, (std::vector<uint8_t>{1, 9}));
  const auto messages = read_messages(usb.from_core_);
  ASSERT_FALSE(messages.empty());
  EXPECT_EQ(messages[0].seq, 0) << "the reply to the taking hello is the new link's first message";
}

TEST_F(HostLinksTest, TheOldLinkIsAnOrdinaryOtherLinkAfterATakeover) {
  uart.inject(hello(1));
  pass();
  platform.uptime_ms_ = EXPIRY;
  usb.inject(hello(2));
  pass();
  uart.from_core_.clear();
  uart.inject(hello(3));
  pass();
  EXPECT_EQ(handler.seqs, (std::vector<uint8_t>{1, 2}));
  const auto messages = read_messages(uart.from_core_);
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].msg_type, ERROR);
}

TEST_F(HostLinksTest, ASilentHostKeepsTheBoardWhileTheOtherLinkSaysNothing) {
  uart.inject(hello(1));
  pass();
  platform.uptime_ms_ = 10 * EXPIRY;
  pass();
  EXPECT_TRUE(links.host_expired());
  EXPECT_EQ(links.host_link(), 0);
  uart.inject(hello(2));
  pass();
  EXPECT_EQ(handler.seqs, (std::vector<uint8_t>{1, 2})) << "the expired host link still works";
  EXPECT_FALSE(links.host_expired()) << "and a command from it renews the claim";
}

TEST_F(HostLinksTest, ACommandOnTheHostLinkRestartsTheSixtySeconds) {
  uart.inject(hello(1));
  pass();
  platform.uptime_ms_ = EXPIRY - 1;
  uart.inject(hello(2));
  pass();
  platform.uptime_ms_ = 2 * EXPIRY - 2;
  pass();
  EXPECT_FALSE(links.host_expired());
  platform.uptime_ms_ = 2 * EXPIRY - 1;
  pass();
  EXPECT_TRUE(links.host_expired());
}

TEST_F(HostLinksTest, AfterAResetTheFirstValidCommandStillTakesTheClaimOnAnyLink) {
  usb.inject(frame(static_cast<uint8_t>(MsgType::GET_STATS), 4, {0}));
  pass();
  EXPECT_EQ(links.host_link(), 1);
  EXPECT_TRUE(handler.resets.empty());
}

TEST_F(HostLinksTest, ATakeoverWaitsWhileTheNewLinkStillHoldsStagedBytes) {
  uart.inject(hello(1));
  pass();
  platform.uptime_ms_ = EXPIRY;
  usb.inject(frame(static_cast<uint8_t>(MsgType::GET_STATS), 5, {0}));
  usb.set_write_budget(0);
  pass();  // the refusal is staged, and the link accepts nothing
  usb.inject(hello(6));
  pass();
  EXPECT_EQ(links.host_link(), 0) << "the hello waits behind the staged answer";
  usb.unlimited();
  pass();
  pass();
  EXPECT_EQ(links.host_link(), 1);
}

}  // namespace
