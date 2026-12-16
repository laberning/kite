/// @file codec_test.cpp
/// @brief The codec's edge cases the spec vectors do not spell out: COBS at block boundaries,
/// the deframer's recovery after garbage, oversize frames, and bodies one byte short or long.
/// @ingroup kite_codec

#include "core/codec/cobs.h"
#include "core/codec/frame.h"
#include "core/codec/messages.h"

#include <gtest/gtest.h>

#include <vector>

namespace {

using namespace kite::codec;
namespace msg = ::bridle;

std::vector<uint8_t> cobs_round_trip(const std::vector<uint8_t> &in) {
  std::vector<uint8_t> enc(in.size() + in.size() / 254 + 2);
  const size_t n = cobs_encode(in.data(), in.size(), enc.data(), enc.size());
  EXPECT_GT(n, 0u);
  for (size_t i = 0; i < n; i++)
    EXPECT_NE(enc[i], 0) << "an encoded frame holds no zero";
  std::vector<uint8_t> dec(in.size() + 1);
  size_t dec_len = 0;
  EXPECT_TRUE(cobs_decode(enc.data(), n, dec.data(), dec.size(), dec_len));
  dec.resize(dec_len);
  return dec;
}

TEST(CobsBuffers, EncodeWithNoRoomAtAllProducesNothing) {
  const uint8_t in[] = {1, 2, 3};
  uint8_t out[1];
  EXPECT_EQ(cobs_encode(in, sizeof(in), out, 0), 0u);
}

TEST(CobsBuffers, EncodeRunningOutOfRoomAfterAZeroProducesNothing) {
  const uint8_t in[] = {0, 0, 0};
  uint8_t out[8];
  EXPECT_EQ(cobs_encode(in, sizeof(in), out, 2), 0u);
  EXPECT_EQ(cobs_encode(in, sizeof(in), out, 4), 4u);
}

TEST(BodyDecoding, AListThatPromisesMoreBytesThanTheBodyHoldsDoesNotDecode) {
  // rx_scan: radio 0, dwell 1000 µs, hold 0, three frequencies announced but one present.
  const uint8_t body[] = {0, 0xE8, 0x03, 0, 0, 3, 0x80, 0x08, 0x08, 0x92};
  RxScan scan;
  EXPECT_FALSE(decode(body, sizeof(body), scan));
}

TEST(FrameBuffers, EncodeFrameWithNoRoomForTheDelimiterProducesNothing) {
  const uint8_t body[] = {1};
  uint8_t wire[16];
  EXPECT_EQ(encode_frame(0x04, 1, body, sizeof(body), wire, 0), 0u);
  EXPECT_EQ(encode_frame(0x04, 1, body, sizeof(body), wire, 1), 0u);  // room for the delimiter only
}

TEST(Cobs, RoundTripsAtBlockBoundaries) {
  for (size_t len : {0u, 1u, 253u, 254u, 255u, 508u}) {
    for (uint8_t fill : {uint8_t{0x00}, uint8_t{0x41}}) {
      std::vector<uint8_t> in(len, fill);
      EXPECT_EQ(cobs_round_trip(in), in) << "len " << len << " fill " << int(fill);
    }
  }
}

TEST(Cobs, RejectsBrokenFrames) {
  size_t n = 0;
  uint8_t out[8];
  const uint8_t zero_inside[] = {0x03, 0x00, 0x01};
  const uint8_t truncated[] = {0x05, 0x01, 0x02};
  EXPECT_FALSE(cobs_decode(zero_inside, sizeof(zero_inside), out, sizeof(out), n));
  EXPECT_FALSE(cobs_decode(truncated, sizeof(truncated), out, sizeof(out), n));
  const uint8_t long_frame[] = {0x09, 1, 2, 3, 4, 5, 6, 7, 8};
  EXPECT_FALSE(cobs_decode(long_frame, sizeof(long_frame), out, 4, n)) << "output capacity is enforced";
}

TEST(Cobs, EncoderRespectsCapacity) {
  const uint8_t in[4] = {1, 2, 3, 4};
  uint8_t out[5];
  EXPECT_EQ(cobs_encode(in, sizeof(in), out, 4), 0u);
  EXPECT_EQ(cobs_encode(in, sizeof(in), out, 5), 5u);
}

TEST(Deframer, RecoversAfterGarbageAndOversizeFrames) {
  uint8_t wire[MAX_WIRE];
  const uint8_t body[] = {0};
  const size_t n = encode_frame(static_cast<uint8_t>(msg::MsgType::RX_ON), 7, body, sizeof(body), wire, sizeof(wire));
  ASSERT_GT(n, 0u);
  Deframer d;
  for (uint8_t b : {0x12, 0x34, 0x00})
    (void) d.feed(b);
  for (int i = 0; i < 600; i++)
    (void) d.feed(0x55);
  EXPECT_EQ(d.feed(0x00), Deframer::Result::INVALID) << "an oversize frame is rejected at its delimiter";
  Deframer::Result last = Deframer::Result::NONE;
  for (size_t i = 0; i < n; i++)
    last = d.feed(wire[i]);
  ASSERT_EQ(last, Deframer::Result::MESSAGE);
  EXPECT_EQ(d.message().seq, 7);
  EXPECT_EQ(d.feed(0x00), Deframer::Result::NONE) << "back-to-back delimiters carry no frame";
}

TEST(EncodeLinkFrame, IsTheFrameWithADelimiterInFrontOfIt) {
  const uint8_t body[] = {1, 2, 3};
  uint8_t frame[MAX_WIRE];
  uint8_t link_frame[MAX_LINK_FRAME];
  const size_t n = encode_frame(0x84, 9, body, sizeof(body), frame, sizeof(frame));
  const size_t m = encode_link_frame(0x84, 9, body, sizeof(body), link_frame, sizeof(link_frame));
  ASSERT_GT(n, 0u);
  ASSERT_EQ(m, n + 1);
  EXPECT_EQ(link_frame[0], 0x00) << "spec §2.2: a frame starts with a delimiter";
  EXPECT_EQ(link_frame[m - 1], 0x00) << "and ends with one";
  EXPECT_TRUE(std::equal(frame, frame + n, link_frame + 1))
      << "encode_frame() is unchanged: every vector keeps its wire";
}

TEST(EncodeLinkFrame, TheLargestMessageFitsMaxLinkFrame) {
  uint8_t body[MAX_BODY];
  std::fill(body, body + sizeof(body), 0x55);
  uint8_t link_frame[MAX_LINK_FRAME];
  const size_t n = encode_link_frame(0x89, 1, body, MAX_BODY, link_frame, sizeof(link_frame));
  ASSERT_GT(n, 0u);
  EXPECT_EQ(encode_link_frame(0x89, 1, body, MAX_BODY, link_frame, n - 1), 0u) << "no room for both delimiters";
  EXPECT_EQ(encode_link_frame(0x89, 1, body, MAX_BODY + 1, link_frame, sizeof(link_frame)), 0u);
  EXPECT_EQ(encode_link_frame(0x89, 1, body, 0, link_frame, 0), 0u);
}

TEST(Deframer, ANoiseByteBeforeALeadingDelimiterIsOneDroppedFrameAndTheFrameDecodes) {
  const uint8_t body[] = {0};
  uint8_t link_frame[MAX_LINK_FRAME];
  const size_t n = encode_link_frame(static_cast<uint8_t>(msg::MsgType::RX_ON), 7, body, sizeof(body), link_frame,
                                     sizeof(link_frame));
  ASSERT_GT(n, 0u);
  Deframer d;
  EXPECT_EQ(d.feed(0x02), Deframer::Result::NONE);  // noise, as a floating line gives
  EXPECT_EQ(d.feed(link_frame[0]), Deframer::Result::INVALID)
      << "the leading delimiter ends the noise: one dropped frame";
  Deframer::Result last = Deframer::Result::NONE;
  for (size_t i = 1; i < n; i++)
    last = d.feed(link_frame[i]);
  ASSERT_EQ(last, Deframer::Result::MESSAGE);
  EXPECT_EQ(d.message().seq, 7);
}

TEST(Deframer, ANoiseByteBeforeAFrameWithoutALeadingDelimiterLosesTheFrame) {
  const uint8_t body[] = {0};
  uint8_t wire[MAX_WIRE];
  const size_t n = encode_frame(static_cast<uint8_t>(msg::MsgType::RX_ON), 7, body, sizeof(body), wire, sizeof(wire));
  Deframer d;
  (void) d.feed(0x02);
  Deframer::Result last = Deframer::Result::NONE;
  for (size_t i = 0; i < n; i++)
    last = d.feed(wire[i]);
  EXPECT_EQ(last, Deframer::Result::INVALID) << "the noise and the frame are one invalid frame";
}

TEST(Deframer, EmptyFramesAreNoFrame) {
  Deframer d;
  for (int i = 0; i < 5; i++)
    EXPECT_EQ(d.feed(0x00), Deframer::Result::NONE);
}

TEST(EncodeFrame, RefusesAnOversizeBody) {
  uint8_t body[MAX_BODY + 1] = {};
  uint8_t wire[MAX_WIRE + 8];
  EXPECT_GT(encode_frame(0x89, 1, body, MAX_BODY, wire, sizeof(wire)), 0u);
  EXPECT_EQ(encode_frame(0x89, 1, body, MAX_BODY + 1, wire, sizeof(wire)), 0u);
}

TEST(Bodies, MustMatchTheirLayoutExactly) {
  const uint8_t rx_on[] = {0, 0x80, 0x08, 0x08, 0x92, 0x01};  // radio 0, 2450 MHz, force
  RxOn t;
  EXPECT_TRUE(decode(rx_on, sizeof(rx_on), t));
  EXPECT_TRUE(t.force());
  EXPECT_EQ(t.freq_hz, 2450000000u);
  EXPECT_FALSE(decode(rx_on, sizeof(rx_on) - 1, t)) << "one byte short";
  const uint8_t long_rx_on[] = {0, 0x80, 0x08, 0x08, 0x92, 0x01, 0xFF};
  EXPECT_FALSE(decode(long_rx_on, sizeof(long_rx_on), t)) << "one byte left over";

  const uint8_t bad_tlv[] = {0, 0x02, 0x05, 0x08};  // set_params: a TLV claiming 5 bytes, 1 present
  SetParams sp;
  EXPECT_FALSE(decode(bad_tlv, sizeof(bad_tlv), sp));
  const uint8_t bad_magic[] = {0xAD, 0x10, 0x07, 0xB1};
  EnterBootloader eb;
  EXPECT_FALSE(decode(bad_magic, sizeof(bad_magic), eb));
  const uint8_t stats_odd[] = {1, 0, 0, 0};  // cmd_seq + 3 bytes: not a whole counter
  Stats st;
  EXPECT_FALSE(decode(stats_odd, sizeof(stats_odd), st));
}

TEST(Bodies, UnknownMessageTypeIsNotVisited) {
  bool visited = false;
  EXPECT_FALSE(visit_body(0x7F, nullptr, 0, [&](const auto &) { visited = true; }));
  EXPECT_FALSE(visited);
}

TEST(Bodies, TxOptionalPartsFollowItsFlags) {
  Tx tx;
  tx.radio = 0;
  tx.freq_hz = 2425000000;
  tx.flags = msg::tx_flags::THEN_RX | msg::tx_flags::CCA;
  tx.cca_threshold_dbm = -75;
  const uint8_t payload[] = {1, 2, 3};
  tx.payload = payload;
  tx.payload_len = sizeof(payload);
  uint8_t body[MAX_BODY];
  ByteWriter w(body, sizeof(body));
  ASSERT_TRUE(encode(tx, w));
  EXPECT_EQ(w.size(), 1u + 4 + 1 + 2 + 1 + 1 + 3) << "no at_time and no strobe bytes";
  Tx back;
  ASSERT_TRUE(decode(body, w.size(), back));
  EXPECT_TRUE(back.then_rx() && back.cca() && !back.has_strobe() && !back.at_time());
  EXPECT_EQ(back.cca_threshold_dbm, -75);
}

TEST(Bodies, RadioDescriptorRoundTrip) {
  RadioDescriptor r;
  r.radio = 1;
  r.profiles = 0x0002;
  r.band_min_hz = 150000000;
  r.band_max_hz = 960000000;
  r.tx_power_min_dbm = -9;
  r.tx_power_max_dbm = 22;
  r.max_payload_bytes = 128;
  r.caps = msg::radio_caps::CCA | msg::radio_caps::RX_SCAN;
  uint8_t buf[32];
  ByteWriter w(buf, sizeof(buf));
  ASSERT_TRUE(encode(r, w));
  RadioDescriptor back;
  ASSERT_TRUE(decode(buf, w.size(), back));
  EXPECT_EQ(back.tx_power_min_dbm, -9);
  EXPECT_EQ(back.caps, r.caps);
  EXPECT_FALSE(decode(buf, w.size() - 1, back));
}

// === The loader's messages (spec §3.3) ===

TEST(LoaderBodies, EnterLoaderDecodesOnlyWithItsMagic) {
  const uint8_t magic[] = {0x4C, 0x44, 0x52, 0x31};  // "LDR1"
  EnterLoader out;
  EXPECT_TRUE(decode(magic, sizeof(magic), out));
  const uint8_t wrong[] = {0x4C, 0x44, 0x52, 0x32};
  EXPECT_FALSE(decode(wrong, sizeof(wrong), out));
  EXPECT_FALSE(decode(magic, sizeof(magic) - 1, out));
  const uint8_t bootloader_magic[] = {0xAD, 0x10, 0x07, 0xB0};  // the other command's magic is not this one's
  EXPECT_FALSE(decode(bootloader_magic, sizeof(bootloader_magic), out));
  uint8_t buf[8];
  ByteWriter w(buf, sizeof(buf));
  ASSERT_TRUE(encode(out, w));
  EXPECT_EQ(std::vector<uint8_t>(buf, buf + w.size()), std::vector<uint8_t>(magic, magic + 4));
}

TEST(LoaderBodies, FwBeginRoundTripsAndRefusesAWrongMagicOrLength) {
  std::vector<uint8_t> hash(FwBegin::SHA256_BYTES, 0x5A);
  std::vector<uint8_t> board(FwBegin::FIELD_BYTES, 0);
  std::vector<uint8_t> version(FwBegin::FIELD_BYTES, 0);
  board[0] = 'b';
  version[0] = 'v';
  FwBegin begin;
  begin.header_version = 1;
  begin.app_proto_major = 0;
  begin.app_proto_minor = 11;
  begin.body_bytes = 123456;
  begin.sha256 = hash.data();
  begin.board = board.data();
  begin.fw_version = version.data();
  uint8_t buf[msg::IMAGE_HEADER_BYTES];
  ByteWriter w(buf, sizeof(buf));
  ASSERT_TRUE(encode(begin, w));
  EXPECT_EQ(w.size(), msg::IMAGE_HEADER_BYTES);
  EXPECT_EQ(std::vector<uint8_t>(buf, buf + 4), (std::vector<uint8_t>{0x42, 0x52, 0x49, 0x4D})) << "BRIM";
  FwBegin back;
  ASSERT_TRUE(decode(buf, sizeof(buf), back));
  EXPECT_EQ(back.body_bytes, 123456u);
  EXPECT_EQ(back.app_proto_minor, 11);
  EXPECT_EQ(back.board[0], 'b');
  EXPECT_EQ(back.sha256[31], 0x5A);
  EXPECT_FALSE(decode(buf, sizeof(buf) - 1, back));
  uint8_t longer[msg::IMAGE_HEADER_BYTES + 1] = {};
  std::copy(buf, buf + sizeof(buf), longer);
  EXPECT_FALSE(decode(longer, sizeof(longer), back));
  buf[3] ^= 0xFF;
  EXPECT_FALSE(decode(buf, sizeof(buf), back));
}

TEST(LoaderBodies, FwBeginKeepsASignatureItDoesNotJudge) {
  std::vector<uint8_t> body(msg::IMAGE_HEADER_BYTES, 0);
  const uint8_t magic[] = {0x42, 0x52, 0x49, 0x4D};  // BRIM
  std::copy(magic, magic + 4, body.begin());
  body[body.size() - FwBegin::SIGNATURE_BYTES] = 0x02;  // a sender that fills the reserved field
  body.back() = 0x59;
  FwBegin begin;
  ASSERT_TRUE(decode(body.data(), body.size(), begin)) << "a signature is reserved, not refused";
  uint8_t buf[msg::IMAGE_HEADER_BYTES];
  ByteWriter w(buf, sizeof(buf));
  ASSERT_TRUE(encode(begin, w));
  EXPECT_EQ(std::vector<uint8_t>(buf, buf + w.size()), body) << "encodes back the bytes it read";
}

TEST(LoaderBodies, FwDataTakesTheRestOfTheBodyAsData) {
  const uint8_t body[] = {0x10, 0x00, 0x00, 0x00, 0xDE, 0xAD};
  FwData out;
  ASSERT_TRUE(decode(body, sizeof(body), out));
  EXPECT_EQ(out.offset, 16u);
  EXPECT_EQ(out.data_len, 2u);
  EXPECT_EQ(out.data[1], 0xAD);
  ASSERT_TRUE(decode(body, 4, out)) << "the layout allows no data; the loader refuses it as a value";
  EXPECT_EQ(out.data_len, 0u);
  EXPECT_FALSE(decode(body, 3, out));
}

TEST(LoaderBodies, ALoadersReadyHasNoMcuAndNoCaps) {
  const uint8_t body[] = {0x00, 0xFF, 0x01, 0x08, 0x01, 0x00};  // cmd_seq, loader marker, revision 1, app_valid 0
  Ready ready;
  ASSERT_TRUE(decode(body, sizeof(body), ready));
  EXPECT_TRUE(ready.from_loader());
  EXPECT_EQ(ready.mcu, 0);
  EXPECT_EQ(ready.caps, 0u);
  EXPECT_TRUE(ready.info.valid());
  uint8_t buf[16];
  ByteWriter w(buf, sizeof(buf));
  ASSERT_TRUE(encode(ready, w));
  EXPECT_EQ(std::vector<uint8_t>(buf, buf + w.size()), std::vector<uint8_t>(body, body + sizeof(body)));
}

TEST(LoaderBodies, AnApplicationsReadyStillHasThem) {
  const uint8_t body[] = {0x00, 0x00, 0x0B, 0x01, 0x00, 0x09, 0x00, 0x00, 0x00};  // proto 0.11, mcu 1, caps 9
  Ready ready;
  ASSERT_TRUE(decode(body, sizeof(body), ready));
  EXPECT_FALSE(ready.from_loader());
  EXPECT_EQ(ready.mcu, 1);
  EXPECT_EQ(ready.caps, 9u);
}

TEST(LoaderBodies, OutOfOrderCarriesTheOffsetExpectedAndNoOtherErrorDoes) {
  Error e;
  e.cmd_seq = 7;
  e.code = static_cast<uint8_t>(msg::ErrorCode::OUT_OF_ORDER);
  e.expected_offset = 0x01020304;
  uint8_t buf[16];
  ByteWriter w(buf, sizeof(buf));
  ASSERT_TRUE(encode(e, w));
  EXPECT_EQ(w.size(), 8u);
  Error back;
  ASSERT_TRUE(decode(buf, w.size(), back));
  EXPECT_EQ(back.expected_offset, 0x01020304u);
  EXPECT_FALSE(decode(buf, w.size() - 1, back)) << "an out_of_order error without the offset is short";
  e.code = static_cast<uint8_t>(msg::ErrorCode::NO_APP);
  ByteWriter w2(buf, sizeof(buf));
  ASSERT_TRUE(encode(e, w2));
  EXPECT_EQ(w2.size(), 4u) << "another code sends no offset";
  EXPECT_FALSE(decode(buf, 8, back)) << "and a body with one is too long";
}

TEST(LoaderBodies, VisitBodyKnowsTheNewCommands) {
  const uint8_t type_end = static_cast<uint8_t>(msg::MsgType::FW_END);
  EXPECT_TRUE(visit_body(type_end, nullptr, 0, [](const auto &) {}));
  EXPECT_FALSE(visit_body(type_end, reinterpret_cast<const uint8_t *>(""), 1, [](const auto &) {}));
  const uint8_t magic[] = {0x4C, 0x44, 0x52, 0x31};
  EXPECT_TRUE(visit_body(static_cast<uint8_t>(msg::MsgType::ENTER_LOADER), magic, sizeof(magic), [](const auto &) {}));
}

}  // namespace
