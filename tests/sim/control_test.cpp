/// @file control_test.cpp
/// @brief `sim/control.h`: every request of spec §11.1 parsed, malformed lines refused with a reason,
/// and requests run on a simulated device: frames come back stamped, holds hold, `air` frames land
/// on the air, and a failed request changes nothing.
/// @ingroup kite_tests

#include "sim/control.h"

#include "support/wire.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace {

using namespace kite::sim;
using namespace kite::test;
namespace codec = kite::codec;
using ::bridle::MsgType;

/// True when @p text contains @p needle.
bool has(const std::string &text, const std::string &needle) { return text.find(needle) != std::string::npos; }

/// The reply as one string, for matching.
std::string joined(const std::vector<std::string> &lines) {
  std::string out;
  for (const auto &line : lines)
    out += line + "\n";
  return out;
}

/// The lines of @p reply that start with @p prefix.
std::vector<std::string> starting(const std::vector<std::string> &reply, const std::string &prefix) {
  std::vector<std::string> out;
  for (const auto &line : reply) {
    if (line.rfind(prefix, 0) == 0)
      out.push_back(line);
  }
  return out;
}

// === Parsing ===

/// Parses @p line; the test fails unless it is a request.
Request parsed(const std::string &line) {
  Request request;
  std::string error;
  EXPECT_TRUE(parse_request(line, request, error)) << line << ": " << error;
  return request;
}

/// The reason @p line is refused; the test fails if it is not.
std::string refusal(const std::string &line) {
  Request request;
  std::string error;
  EXPECT_FALSE(parse_request(line, request, error)) << line;
  EXPECT_FALSE(error.empty()) << line;
  return error;
}

TEST(ControlParse, PlainRequests) {
  EXPECT_EQ(parsed("now").kind, Request::Kind::NOW);
  EXPECT_EQ(parsed("reset").kind, Request::Kind::RESET);
  EXPECT_EQ(parsed("air_log").kind, Request::Kind::AIR_LOG);
}

TEST(ControlParse, AdvanceTakesMicrosecondsAndAnOptionalStop) {
  Request plain = parsed("advance 1500");
  EXPECT_EQ((plain.kind == Request::Kind::ADVANCE), true);
  EXPECT_EQ(plain.us, 1500U);
  EXPECT_FALSE(plain.stop);
  EXPECT_TRUE(parsed("advance 7 stop").stop);
  EXPECT_EQ(parsed("  advance   9   ").us, 9U);  // whitespace does not matter
}

TEST(ControlParse, HoldTakesALinkOnOrOffAndABufferSize) {
  const Request on = parsed("hold 1 on");
  EXPECT_EQ((on.link), 1U);
  EXPECT_TRUE(on.on);
  EXPECT_EQ(on.capacity, 0U);  // the default: the host takes nothing
  EXPECT_EQ(parsed("hold 0 on 64").capacity, 64U);
  EXPECT_FALSE(parsed("hold 0 off").on);
}

TEST(ControlParse, LinkCloseAndOpenTakeTheUsbLikeLink) {
  EXPECT_EQ(parsed("link_close 1").kind, Request::Kind::LINK_CLOSE);
  EXPECT_EQ(parsed("link_open 1").kind, Request::Kind::LINK_OPEN);
  EXPECT_EQ(parsed("link_open 1").link, 1U);
  EXPECT_NE(refusal("link_close 0").find("no DTR"), std::string::npos) << "link 0 is UART-like";
  EXPECT_NE(refusal("link_open 2").find("link 0 or 1"), std::string::npos);
  EXPECT_NE(refusal("link_close").find("argument"), std::string::npos);
}

TEST(ControlParse, AirTakesTheFrameAsAFlatJsonObject) {
  const Request request =
      parsed(R"(air {"freq_hz":2450000000,"t_us":1234,"psdu_hex":"01696f0a","fcs":"bad","sfd":167,"level_dbm":-45})");
  EXPECT_EQ(request.frame.freq_hz, 2450000000U);
  EXPECT_EQ(request.frame.start_us, 1234U);
  EXPECT_EQ(request.frame.sync_us, 1234U + 160);
  EXPECT_EQ(request.frame.sfd, 167);
  EXPECT_EQ(request.frame.level_dbm, -45);
  EXPECT_EQ(request.frame.psdu.size(), 6U);  // four bytes and the FCS
  EXPECT_FALSE(SimAir::fcs_ok(request.frame.psdu));
  EXPECT_EQ(request.frame.end_us, 1234U + 160 + (1 + 6) * 32);
}

TEST(ControlParse, AirDefaultsToTheIoSfdALevelOfMinus60AndAGoodFcs) {
  const Request request = parsed(R"(air {"freq_hz":2450000000,"t_us":0,"psdu_hex":"aa"})");
  EXPECT_EQ(request.frame.sfd, 0x56);
  EXPECT_EQ(request.frame.level_dbm, -60);
  EXPECT_TRUE(SimAir::fcs_ok(request.frame.psdu));
}

TEST(ControlParse, MalformedLinesAreRefusedWithAReason) {
  EXPECT_TRUE(has(refusal(""), "empty"));
  EXPECT_TRUE(has(refusal("dance"), "unknown request"));
  EXPECT_TRUE(has(refusal("now now"), "argument"));
  EXPECT_TRUE(has(refusal("advance"), "argument"));
  EXPECT_TRUE(has(refusal("advance 0"), "at least 1"));
  EXPECT_TRUE(has(refusal("advance -5"), "at least 1"));
  EXPECT_TRUE(has(refusal("advance ten"), "at least 1"));
  EXPECT_TRUE(has(refusal("advance 5 go"), "stop"));
  EXPECT_TRUE(has(refusal("hold 2 on"), "link 0 or 1"));
  EXPECT_TRUE(has(refusal("hold 0 maybe"), "on"));
  EXPECT_TRUE(has(refusal("hold 0 off 5"), "buffer size"));
  EXPECT_TRUE(has(refusal("hold 0 on many"), "buffer size"));
  EXPECT_TRUE(has(refusal("reset now"), "argument"));
}

TEST(ControlParse, MalformedAirFramesAreRefusedWithAReason) {
  EXPECT_TRUE(has(refusal("air"), "JSON object"));
  EXPECT_TRUE(has(refusal("air nonsense"), "JSON object"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0})"), "psdu_hex"));
  EXPECT_TRUE(has(refusal(R"(air {"t_us":0,"psdu_hex":"aa"})"), "freq_hz"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"psdu_hex":"aa"})"), "t_us"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":"abc"})"), "psdu_hex"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":"zz"})"), "psdu_hex"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":""})"), "psdu_hex"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":")" + std::string(252, 'a') + R"("})"), "psdu_hex"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":"aa","fcs":"maybe"})"), "fcs"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":"aa","sfd":300})"), "sfd"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":"aa","level_dbm":-200})"), "level_dbm"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":"fast","t_us":0,"psdu_hex":"aa"})"), "freq_hz"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":"aa","colour":1})"), "unknown key"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"freq_hz":2,"t_us":0,"psdu_hex":"aa"})"), "twice"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":"aa"} trailing)"), "follows"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":"aa")"), "closed"));
  EXPECT_TRUE(has(refusal(R"(air {freq_hz:1})"), "key"));
}

TEST(ControlParse, AGfskRawAirFrameCarriesItsPreambleBitRateSyncWordAndPayload) {
  Request r;
  std::string error;
  ASSERT_TRUE(parse_request(
      R"(air {"freq_hz":868950000,"t_us":1000,"preamble_bytes":1024,"bitrate_bps":38400,"sync_hex":"57fd99","payload_hex":"a0f0","level_dbm":-70})",
      r, error))
      << error;
  EXPECT_EQ(r.kind, Request::Kind::AIR);
  EXPECT_EQ(r.frame.profile, SimAir::Profile::GFSK);
  EXPECT_EQ(r.frame.freq_hz, 868950000U);
  EXPECT_EQ(r.frame.start_us, 1000U);
  EXPECT_EQ(r.frame.preamble_bytes, 1024);
  EXPECT_EQ(r.frame.bitrate_bps, 38400U);
  EXPECT_EQ(r.frame.sync, (std::vector<uint8_t>{0x57, 0xFD, 0x99}));
  EXPECT_EQ(r.frame.psdu, (std::vector<uint8_t>{0xA0, 0xF0}));
  EXPECT_EQ(r.frame.level_dbm, -70);
  EXPECT_EQ(r.frame.sync_us, 1000U + 213958U);  // timed like the scenarios time it
  EXPECT_EQ(r.frame.end_us, 1000U + 214375U);
}

TEST(ControlParse, AGfskRawAirFrameWithoutSyncWordOrPayloadIsAPreambleAlone) {
  Request r;
  std::string error;
  ASSERT_TRUE(parse_request(R"(air {"freq_hz":868250000,"t_us":0,"preamble_bytes":480,"bitrate_bps":38400})", r, error))
      << error;
  EXPECT_TRUE(r.frame.sync.empty());
  EXPECT_TRUE(r.frame.psdu.empty());
  EXPECT_EQ(r.frame.end_us, 100000U);
}

TEST(ControlParse, MalformedGfskRawAirFramesAreRefusedWithAReason) {
  const std::string base = R"(air {"freq_hz":868950000,"t_us":0)";
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0})"), "psdu_hex"));
  EXPECT_TRUE(has(refusal(base + R"(,"preamble_bytes":8})"), "bitrate_bps"));
  EXPECT_TRUE(has(refusal(base + R"(,"bitrate_bps":38400})"), "preamble_bytes"));
  EXPECT_TRUE(has(refusal(base + R"(,"preamble_bytes":0,"bitrate_bps":38400})"), "preamble_bytes"));
  EXPECT_TRUE(has(refusal(base + R"(,"preamble_bytes":65536,"bitrate_bps":38400})"), "preamble_bytes"));
  EXPECT_TRUE(has(refusal(base + R"(,"preamble_bytes":8,"bitrate_bps":0})"), "bitrate_bps"));
  EXPECT_TRUE(has(refusal(base + R"(,"preamble_bytes":8,"bitrate_bps":38400,"sync_hex":"zz"})"), "sync_hex"));
  EXPECT_TRUE(
      has(refusal(base + R"(,"preamble_bytes":8,"bitrate_bps":38400,"sync_hex":"0102030405060708ff"})"), "sync_hex"));
  EXPECT_TRUE(has(refusal(base + R"(,"preamble_bytes":8,"bitrate_bps":38400,"payload_hex":""})"), "payload_hex"));
  EXPECT_TRUE(has(
      refusal(base + R"(,"preamble_bytes":8,"bitrate_bps":38400,"payload_hex":")" + std::string(512, 'a') + R"("})"),
      "payload_hex"));
  EXPECT_TRUE(has(refusal(base + R"(,"preamble_bytes":8,"bitrate_bps":38400,"fcs":"good"})"), "802.15.4"));
  EXPECT_TRUE(has(refusal(base + R"(,"preamble_bytes":8,"bitrate_bps":38400,"sfd":86})"), "802.15.4"));
}

TEST(ControlParse, AnAir802154FrameCannotCarryGfskFields) {
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":"aa","preamble_bytes":8})"), "gfsk_raw"));
  EXPECT_TRUE(has(refusal(R"(air {"freq_hz":1,"t_us":0,"psdu_hex":"aa","payload_hex":"aa"})"), "gfsk_raw"));
}

// === Running requests ===

/// A control channel on a fresh device, with a trace.
class ControlTest : public ::testing::Test {
 public:
  SimDevice device;
  std::ostringstream trace_text;
  Trace trace{trace_text};
  Control control{device, &trace};

  /// Puts a command frame on link @p link as the host does.
  void send(size_t link, MsgType type, uint8_t seq, const std::vector<uint8_t> &body = {}) {
    const auto wire = frame(static_cast<uint8_t>(type), seq, body);
    control.host_bytes(link, wire.data(), wire.size());
  }
};

TEST_F(ControlTest, NowReportsTheTimeAndTheBootReadyComesFirstOnBothLinks) {
  const auto reply = control.handle("now");
  ASSERT_GE(reply.size(), 3U);
  EXPECT_EQ(reply.back(), "ok");
  EXPECT_EQ(reply[reply.size() - 2], "now 0");
  const auto frames = starting(reply, "frame ");
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[0].rfind("frame 0 0 80", 0), 0U) << frames[0];  // link 0, at 0 µs, a `ready` (0x80)
  EXPECT_EQ(frames[1].rfind("frame 1 0 80", 0), 0U) << frames[1];
  for (const std::string &line : frames)
    EXPECT_EQ(line.substr(line.rfind(' ')), " 1") << "one delimiter in front of the message (spec §11.1): " << line;
}

TEST_F(ControlTest, AHostCommandIsAnsweredAtTheTimeItIsTakenIn) {
  control.handle("now");
  control.handle("advance 5000");
  send(0, MsgType::HELLO, 7);
  const auto reply = control.handle("advance 1");
  const auto frames = starting(reply, "frame 0 ");
  ASSERT_EQ(frames.size(), 1U);
  // ready: msg_type 0x80, counter 1 (the boot ready was 0), cmd_seq 7, at 5000 µs.
  EXPECT_EQ(frames[0].rfind("frame 0 5000 8001", 0), 0U) << frames[0];
  EXPECT_TRUE(has(frames[0], "8001"
                             "07"));
}

TEST_F(ControlTest, TheRepliesOfARequestAreTheFramesItProducedThenItsOwnLines) {
  const auto reply = control.handle("advance 10");
  ASSERT_GE(reply.size(), 2U);
  EXPECT_EQ(reply[reply.size() - 2].rfind("now ", 0), 0U);
  EXPECT_EQ(reply.back(), "ok");
  for (size_t i = 0; i + 2 < reply.size(); i++)
    EXPECT_EQ(reply[i].rfind("frame ", 0), 0U);
}

/// Configures radio 0 as Home IO Control does and starts it receiving on channel 15 (2425 MHz).
void listen(ControlTest &t) {
  t.send(0, MsgType::HELLO, 1);
  t.send(0, MsgType::SET_PARAMS, 2, {0, 0x04, 1, 0, 0x01, 1, 0x56});
  t.send(0, MsgType::RX_ON, 3, {0, 0x40, 0x90, 0x8A, 0x90, 0});
  t.control.handle("advance 1");
}

TEST_F(ControlTest, AdvanceWithStopEndsAtTheFirstMessage) {
  control.handle("now");
  listen(*this);
  control.handle(R"(air {"freq_hz":2425000000,"t_us":3000,"psdu_hex":"01696f0a00fedcba123456000103"})");
  const auto reply = control.handle("advance 100000 stop");
  // The frame ends at 3000 + 160 + 17 * 32 = 3704, and the rx_frame is written then: nothing later runs.
  const auto frames = starting(reply, "frame 0 ");
  ASSERT_EQ(frames.size(), 1U) << joined(reply);
  EXPECT_EQ(frames[0].rfind("frame 0 3704 ", 0), 0U) << frames[0];
  EXPECT_EQ(control.handle("now")[0], "now 3704");
}

TEST_F(ControlTest, AdvanceWithoutStopRunsTheWholeInterval) {
  control.handle("now");
  listen(*this);
  control.handle(R"(air {"freq_hz":2425000000,"t_us":3000,"psdu_hex":"01696f0a00fedcba123456000103"})");
  control.handle("advance 100000");
  EXPECT_EQ(control.handle("now")[0], "now 100001");
}

TEST_F(ControlTest, ResetPulsesTheResetLineAndTheReadyCarriesCausePin) {
  control.handle("now");
  send(0, MsgType::HELLO, 1);
  control.handle("advance 1");
  const auto reply = control.handle("reset");
  const auto frames = starting(reply, "frame 0 ");
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].rfind("frame 0 1 8000", 0), 0U) << frames[0];  // counter back at 0
  // The reset_cause info TLV (length 1) closes the body: value 1 = pin.
  char tail[8];
  std::snprintf(tail, sizeof(tail), "%02x0101", static_cast<unsigned>(::bridle::InfoId::RESET_CAUSE));
  EXPECT_TRUE(has(frames[0], tail)) << frames[0];
}

TEST_F(ControlTest, HoldWithdrawsTheHostAndReleaseDeliversWhatWaited) {
  control.handle("now");
  send(0, MsgType::HELLO, 1);
  control.handle("advance 1");
  control.handle("hold 0 on");
  send(0, MsgType::HELLO, 2);
  const auto held = control.handle("advance 100");
  EXPECT_TRUE(starting(held, "frame ").empty());  // the reply waits in the core
  const auto released = control.handle("hold 0 off");
  ASSERT_EQ(starting(released, "frame 0 ").size(), 1U) << joined(released);
  EXPECT_TRUE(has(released[0], "8002"
                               "02"))
      << released[0];  // counter 2, cmd_seq 2
}

TEST_F(ControlTest, LinkCloseReleasesTheUsbClaimAndLinkOpenWithNoHostLinkRestagesTheBootReady) {
  control.handle("now");
  const auto closed = control.handle("link_close 1");
  EXPECT_EQ(closed.back(), "ok");
  auto reopened = control.handle("link_open 1");
  ASSERT_EQ(starting(reopened, "frame 1 ").size(), 1U) << joined(reopened);  // no host link chosen yet: ready again
  send(1, MsgType::HELLO, 1);
  control.handle("advance 1");
  control.handle("link_close 1");  // the host link is released
  send(0, MsgType::GET_STATS, 2, {0});
  const auto refused = control.handle("advance 1");
  EXPECT_TRUE(has(joined(refused), "frame 0 ")) << "a command other than hello is still refused (link_in_use)";
  send(0, MsgType::HELLO, 3);
  const auto taken = control.handle("advance 1");
  EXPECT_EQ(starting(taken, "frame 0 ").size(), 1U) << "the ready of the takeover, on the new link";
}

TEST_F(ControlTest, LinkCloseOnTheUartLikeLinkIsRefusedWithOneErrorLine) {
  const auto reply = control.handle("link_close 0");
  ASSERT_EQ(reply.size(), 1U);
  EXPECT_TRUE(has(reply[0], "error "));
}

TEST_F(ControlTest, AirLogListsTheFramesTheDeviceTransmitted) {
  control.handle("now");
  send(0, MsgType::HELLO, 1);
  send(0, MsgType::SET_PARAMS, 2, {0, 0x04, 1, 0, 0x01, 1, 0x56});
  control.handle("advance 1000");
  codec::Tx tx;
  tx.freq_hz = 2450000000U;
  const uint8_t payload[] = {1, 2, 3};
  tx.payload = payload;
  tx.payload_len = sizeof(payload);
  const auto wire = frame_of(MsgType::TX, 3, tx);
  control.host_bytes(0, wire.data(), wire.size());
  control.handle("advance 10000");
  const auto log = starting(control.handle("air_log"), "tx ");
  ASSERT_EQ(log.size(), 1U);
  std::istringstream fields(log[0]);
  std::string word;
  uint64_t freq = 0;
  uint64_t start = 0;
  uint64_t sync = 0;
  uint64_t end = 0;
  unsigned sfd = 0;
  std::string psdu;
  fields >> word >> freq >> start >> sync >> end >> sfd >> psdu;
  EXPECT_EQ(freq, 2450000000U);
  EXPECT_GE(start, 1000U);
  EXPECT_LE(start, 1000U + 1000U);  // inside the start-latency bound of spec §5
  EXPECT_EQ(sync, start + 160);
  EXPECT_EQ(end, sync + (1 + 5) * 32);  // the PHR and 3 payload bytes plus the 2-byte FCS
  EXPECT_EQ(sfd, 0x56U);
  EXPECT_EQ(psdu.rfind("010203", 0), 0U) << psdu;
  EXPECT_EQ(psdu.size(), 10U);
}

TEST_F(ControlTest, AnAirFrameInThePastIsRefusedAndChangesNothing) {
  control.handle("advance 5000");
  const auto reply = control.handle(R"(air {"freq_hz":2450000000,"t_us":100,"psdu_hex":"aa"})");
  ASSERT_EQ(reply.size(), 1U);
  EXPECT_EQ(reply[0].rfind("error ", 0), 0U);
  EXPECT_TRUE(has(reply[0], "before now"));
  EXPECT_EQ(control.handle("now")[0], "now 5000");
}

TEST_F(ControlTest, AMalformedRequestIsAnsweredWithOneErrorLine) {
  const auto reply = control.handle("advance banana");
  ASSERT_EQ(reply.size(), 1U);
  EXPECT_EQ(reply[0].rfind("error ", 0), 0U);
}

TEST_F(ControlTest, TheTraceHoldsLinkZeroInBothDirectionsInTheSpecFormat) {
  control.handle("now");
  send(0, MsgType::HELLO, 1);
  send(1, MsgType::HELLO, 1);  // link 1 is not traced
  control.handle("advance 1");
  const std::string text = trace_text.str();
  EXPECT_TRUE(has(text, "[bridle] < 0 80")) << text;                 // the boot ready
  EXPECT_TRUE(has(text, "[bridle] > 0 01")) << text;                 // the hello: msg_type 0x01
  EXPECT_EQ(std::count(text.begin(), text.end(), '\n'), 3) << text;  // ready, hello, ready(cmd_seq 1)
}

TEST_F(ControlTest, AMalformedCommandIsTracedToo) {
  control.handle("now");
  const auto wire = frame(static_cast<uint8_t>(MsgType::RX_ON), 9, {0, 0});  // two bytes short
  control.host_bytes(0, wire.data(), wire.size());
  control.handle("advance 1");
  EXPECT_TRUE(has(trace_text.str(), "[bridle] > 0 0309")) << trace_text.str();
}

TEST_F(ControlTest, AnInvalidFrameIsNotAMessageAndIsNotTraced) {
  control.handle("now");
  const std::vector<uint8_t> garbage = {0x05, 0x01, 0x02, 0x03, 0x00};
  control.host_bytes(0, garbage.data(), garbage.size());
  control.handle("advance 1");
  EXPECT_FALSE(has(trace_text.str(), "[bridle] >"));
}

TEST_F(ControlTest, AirLogListsGfskTransmissionsAsTxgLinesAndTheOthersAsTxLines) {
  control.handle("now");
  send(0, MsgType::HELLO, 1);
  // radio 1: gfsk_raw with the io 868 setup, then a tx with a 16-byte payload and a 8-byte preamble default.
  const std::vector<uint8_t> setup{1,    0x04, 1,    1,    0x07, 4, 0x00, 0x96, 0x00, 0x00, 0x08, 4,
                                   0x00, 0x4B, 0x00, 0x00, 0x0B, 3, 0x57, 0xFD, 0x99, 0x0C, 1,    48};
  send(0, MsgType::SET_PARAMS, 2, setup);
  control.handle("advance 1");
  const std::vector<uint8_t> payload(16, 0xA0);
  kite::codec::Tx tx;
  tx.radio = 1;
  tx.freq_hz = 868950000U;
  tx.payload = payload.data();
  tx.payload_len = static_cast<uint8_t>(payload.size());
  const auto tx_wire = frame_of(MsgType::TX, 3, tx);
  control.host_bytes(0, tx_wire.data(), tx_wire.size());
  control.handle("advance 20000");
  const auto log = control.handle("air_log");
  const auto txg = starting(log, "txg ");
  ASSERT_EQ(txg.size(), 1U) << joined(log);
  EXPECT_TRUE(has(txg[0], "txg 868950000 "));
  EXPECT_TRUE(has(txg[0], " 38400 8 57fd99 a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0")) << txg[0];
  EXPECT_TRUE(starting(log, "tx ").empty());
}

}  // namespace
