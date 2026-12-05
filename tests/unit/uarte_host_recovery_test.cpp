/// @file uarte_host_recovery_test.cpp
/// @brief The UART link after an overrun, seen from the host: a command that lies in a held buffer (ADR 0015) is
/// released by the input a host without a reset line sends in its recovery (a `hello` repeated until it is answered,
/// spec §7), a reset (the recovery of a host with a reset line) clears the hold, and the lost byte is counted in
/// `stats.link_err` once per report. The UARTE is the model FakeUarte, the host
/// link and its parser are the real ones (HostLinks and the deframer), the command handler records what it is given.
///
/// What a test cannot show: that a host's reset line works (a reset restarts the firmware, which a host test does not
/// model beyond UarteRxStream::begin()), and the real UARTE's overrun behaviour, which only the bench shows.
/// @ingroup kite_tests

#include "core/host_link.h"

#include "models/nrf52840_uarte_rx.h"
#include "support/fake_hal.h"
#include "support/fake_uarte.h"
#include "support/wire.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace {

using namespace kite::core;
using namespace kite::test;
using ::bridle::MsgType;
using kite::models::nrf52840::UARTE_RX_CHUNK;
using kite::models::nrf52840::UarteRxStream;

constexpr uint8_t HELLO = static_cast<uint8_t>(MsgType::HELLO);
constexpr uint8_t GET_STATS = static_cast<uint8_t>(MsgType::GET_STATS);

/// A LinkHal over the model: read() returns what the model's main loop obtained, take_rx_lost() what UarteLink's
/// reports (the lost bytes and the overrun flags counted since the last call, as one number).
class UarteModelLink : public kite::hal::LinkHal {
 public:
  explicit UarteModelLink(FakeUarte &uarte) : uarte_(uarte) {}
  size_t read(uint8_t *buffer, size_t capacity) override {
    size_t n = 0;
    while (n < capacity && next_ < uarte_.delivered().size())
      buffer[n++] = uarte_.delivered()[next_++].value;
    return n;
  }
  size_t write(const uint8_t *, size_t length) override { return length; }
  uint32_t take_rx_lost() override {
    const uint32_t total = uarte_.stream().lost() + uarte_.overrun_flags();
    const uint32_t fresh = total - reported_;
    reported_ = total;
    return fresh;
  }

 private:
  FakeUarte &uarte_;      ///< The receive path under test.
  size_t next_{0};        ///< Index of the next delivered byte read() returns.
  uint32_t reported_{0};  ///< What take_rx_lost() has reported.
};

/// Records the `seq` of every command it is given and answers none.
class Recorder : public CommandHandler {
 public:
  void handle_command(const kite::codec::Message &m, bool /*loader_served*/) override { seqs.push_back(m.seq); }
  void reset_protocol_state(bool) override {}
  [[nodiscard]] bool ready_for_command() const override { return true; }
  std::vector<uint8_t> seqs;  ///< `seq` of every command handled.
};

/// A UART host that lost a byte to an overrun: a stray byte is lost at the start (an overrun flag), then a command
/// (`get_stats`, seq 1) arrives whole and lies in the buffer the overrun holds.
class OverrunHostTest : public ::testing::Test {
 protected:
  FakeUarte uarte{timing()};
  UarteModelLink link{uarte};
  Stats stats;
  EventQueue queue{stats};
  FakePlatform platform;
  HostLinks links{queue, stats, platform};
  Recorder handler;

  static FakeUarte::Timing timing() {
    FakeUarte::Timing t;
    t.write_delay_us = 6;
    return t;
  }

  void SetUp() override {
    ASSERT_EQ(links.add_link(link), 0);
    uarte.send({0x55}, 50);
    uarte.drop_last_queued_byte();
    uarte.send(frame(GET_STATS, 1), 60);
  }

  /// Runs the model to @p until_us and one pass of the host link.
  void run(uint32_t until_us) {
    uarte.run_until(until_us);
    links.poll_rx(handler);
  }
};

TEST_F(OverrunHostTest, ACommandBehindAnOverrunWaitsInTheHeldBufferAndTheLossIsCountedOnce) {
  run(100000);
  EXPECT_TRUE(handler.seqs.empty()) << "the held buffer is handed over only when it is full";
  EXPECT_EQ(stats.link_err, 1U) << "the overrun is counted once, whatever number of passes see it";
  run(200000);
  EXPECT_EQ(stats.link_err, 1U);
}

TEST_F(OverrunHostTest, TheHostsHelloRepeatedAfterItsCommandTimeoutReleasesTheHeldCommand) {
  run(100000);  // the host's command timeout (100 ms, spec §7) passes with no reply
  ASSERT_TRUE(handler.seqs.empty());
  const std::vector<uint8_t> hello = frame(HELLO, 2);
  const size_t held = frame(GET_STATS, 1).size();
  // The buffer is full after (UARTE_RX_CHUNK - held) more bytes, so this many hello frames end the hold, and no fewer.
  const size_t hellos_needed = (UARTE_RX_CHUNK - held + hello.size() - 1) / hello.size();
  ASSERT_GT(hellos_needed, 1U) << "one hello does not fill the buffer: the test is about a recovery that repeats";
  uint32_t t = 100000;
  size_t sent = 0;
  while (handler.seqs.empty() && sent < 3 * hellos_needed) {
    uarte.send(hello, t + 100);
    sent++;
    t += 100000;  // the interval does not matter to the hold (spec §7 leaves it to the host); 100 ms keeps it short
    run(t);
  }
  ASSERT_FALSE(handler.seqs.empty()) << "a host that keeps sending hello is never held for ever";
  EXPECT_EQ(sent, hellos_needed) << "the command is released as soon as the buffer is full";
  EXPECT_EQ(handler.seqs.front(), 1) << "the held command comes first, in order";
  run(t + 1000);
  EXPECT_GE(handler.seqs.size(), 2U) << "the hellos behind it follow: partial hand-over resumed with the next buffer";
}

TEST(UarteReset, AResetClearsTheHoldSoTheNextCommandIsHandedOverAtOnce) {
  // A pin reset restarts the firmware, which calls UarteLink::begin() and so UarteRxStream::begin(): nothing of the
  // held state outlives it. This is the stream's part of that; the reset itself is not modelled.
  UarteRxStream stream;
  stream.begin(0);
  stream.deliver_partial(5, true);  // an overrun flag: held
  uint8_t out[UARTE_RX_CHUNK];
  stream.deliver_partial(9, false);
  ASSERT_EQ(stream.read(out, sizeof(out)), 0U) << "held";
  stream.begin(1000);  // the firmware starts again, the hardware count starts anew
  stream.buffer(0)[0] = 0xAB;
  stream.deliver_partial(1001, false);
  ASSERT_EQ(stream.read(out, sizeof(out)), 1U);
  EXPECT_EQ(out[0], 0xAB);
}

TEST(UarteOverrunCount, EveryByteAnOverrunCostIsCountedNotOnlyTheFlag) {
  FakeUarte::Timing timing;
  timing.write_delay_us = 6;
  FakeUarte uarte(timing);
  // Three bytes lost within one pass of the main loop: one flag, three bytes.
  uarte.send({1}, 50);
  uarte.drop_last_queued_byte();
  uarte.send({2}, 60);
  uarte.drop_last_queued_byte();
  uarte.send({3}, 70);
  uarte.drop_last_queued_byte();
  uarte.send(std::vector<uint8_t>(UARTE_RX_CHUNK, 9), 80);
  uarte.run_until(80 + 10 * UARTE_RX_CHUNK + 2000);
  EXPECT_EQ(uarte.stream().overrun_lost(), 3U);
  EXPECT_EQ(uarte.stream().lost(), 3U);
  EXPECT_LE(uarte.overrun_flags(), 3U) << "the flag count is a lower bound";
}

}  // namespace
