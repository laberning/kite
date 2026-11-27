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

}  // namespace
