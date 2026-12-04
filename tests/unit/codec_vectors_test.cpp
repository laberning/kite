/// @file codec_vectors_test.cpp
/// @brief Every vector of the spec's vectors.yaml through Kite's codec: each valid wire frame
/// deframes to its decoded bytes, its body decodes as its message type and encodes back byte for
/// byte, and re-framing gives the wire bytes again; each invalid frame is rejected. The vectors
/// come from the header generated from the Bridle release's `vectors.yaml`, so every implementation tests against
/// the same bytes.
/// @ingroup kite_codec

#include "bridle_vectors.h"
#include "core/codec/frame.h"
#include "core/codec/messages.h"

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace kite::codec;
namespace spec = ::bridle;

std::vector<const spec::Vector *> vectors(bool valid) {
  std::vector<const spec::Vector *> out;
  for (const spec::Vector &v : spec::VECTORS)
    if (v.valid == valid)
      out.push_back(&v);
  return out;
}

std::string vector_name(const ::testing::TestParamInfo<const spec::Vector *> &info) { return info.param->name; }

/// Feeds a whole wire frame; the result of the byte that ends it (its 0x00 delimiter).
Deframer::Result feed_all(Deframer &d, const uint8_t *wire, size_t len) {
  Deframer::Result last = Deframer::Result::NONE;
  for (size_t i = 0; i < len; i++)
    last = d.feed(wire[i]);
  return last;
}

class ValidVector : public ::testing::TestWithParam<const spec::Vector *> {};

TEST_P(ValidVector, DeframesDecodesAndEncodesBack) {
  const spec::Vector &v = *GetParam();
  Deframer d;
  ASSERT_EQ(feed_all(d, v.wire, v.wire_len), Deframer::Result::MESSAGE);
  ASSERT_EQ(d.decoded_len(), v.decoded_len);
  EXPECT_EQ(std::memcmp(d.decoded(), v.decoded, v.decoded_len), 0);
  const Message &m = d.message();
  EXPECT_EQ(m.msg_type, v.msg_type);
  EXPECT_EQ(m.seq, v.seq);

  uint8_t body[MAX_BODY];
  size_t body_len = 0;
  const bool decoded = visit_body(m.msg_type, m.body, m.body_len, [&](const auto &fields) {
    ByteWriter w(body, sizeof(body));
    ASSERT_TRUE(encode(fields, w));
    body_len = w.size();
  });
  ASSERT_TRUE(decoded) << "body does not decode as " << v.msg_type_name;
  ASSERT_EQ(body_len, m.body_len);
  EXPECT_EQ(std::memcmp(body, m.body, body_len), 0) << "re-encoded body differs";

  uint8_t wire[MAX_WIRE];
  ASSERT_EQ(encode_frame(m.msg_type, m.seq, body, body_len, wire, sizeof(wire)), v.wire_len);
  EXPECT_EQ(std::memcmp(wire, v.wire, v.wire_len), 0) << "re-framed wire bytes differ";
}

INSTANTIATE_TEST_SUITE_P(SpecVectors, ValidVector, ::testing::ValuesIn(vectors(true)), vector_name);

class InvalidVector : public ::testing::TestWithParam<const spec::Vector *> {};

TEST_P(InvalidVector, IsRejected) {
  const spec::Vector &v = *GetParam();
  Deframer d;
  // An invalid vector may lack its delimiter (a truncated frame); end it here so it is judged.
  Deframer::Result result = feed_all(d, v.wire, v.wire_len);
  if (v.wire[v.wire_len - 1] != 0x00)
    result = d.feed(0x00);
  EXPECT_EQ(result, Deframer::Result::INVALID) << v.reject_reason;
}

INSTANTIATE_TEST_SUITE_P(SpecVectors, InvalidVector, ::testing::ValuesIn(vectors(false)), vector_name);

TEST(SpecVectors, CoverEveryMessageType) {
  // Every message type of the .ksy has a vector, so the round trip above reaches every body codec.
  for (const auto type : {spec::MsgType::HELLO,        spec::MsgType::SET_PARAMS,
                          spec::MsgType::RX_ON,        spec::MsgType::RX_SCAN,
                          spec::MsgType::IDLE,         spec::MsgType::TX,
                          spec::MsgType::GET_RSSI,     spec::MsgType::GET_STATS,
                          spec::MsgType::SOFT_RESET,   spec::MsgType::ENTER_BOOTLOADER,
                          spec::MsgType::READY,        spec::MsgType::PARAMS_ACK,
                          spec::MsgType::ACK,          spec::MsgType::RX_START,
                          spec::MsgType::RX_FRAME,     spec::MsgType::RX_ABORT,
                          spec::MsgType::TX_DONE,      spec::MsgType::RSSI,
                          spec::MsgType::STATS,        spec::MsgType::ERROR,
                          spec::MsgType::LOG,          spec::MsgType::RX_OVERFLOW,
                          spec::MsgType::ENTER_LOADER, spec::MsgType::FW_BEGIN,
                          spec::MsgType::FW_DATA,      spec::MsgType::FW_END,
                          spec::MsgType::LOADER_EXIT}) {
    bool found = false;
    for (const spec::Vector *v : vectors(true))
      found |= v->msg_type == static_cast<uint8_t>(type);
    EXPECT_TRUE(found) << "no vector for msg_type 0x" << std::hex << static_cast<int>(type);
  }
}

}  // namespace
