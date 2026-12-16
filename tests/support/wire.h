#pragma once

/// @file wire.h
/// @brief Helpers to speak Bridle in tests: build the frame of a command, and read back what the
/// core wrote to a link as decoded messages.
/// @ingroup kite_tests

#include "core/codec/frame.h"
#include "core/codec/messages.h"
#include "sim/lead_counter.h"
#include "support/vectors.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace kite::test {

/// The strobe of the io 2.4 GHz long wake-up train as spec vector `tx_io2g4_wake_strobe` has it: its count, period,
/// main gap and counter fields. The template is not set: it would point into the vector's body.
inline codec::Strobe io_long_strobe() {
  codec::Tx tx;
  const std::vector<uint8_t> body = vector_body("tx_io2g4_wake_strobe");
  if (!codec::decode(body.data(), body.size(), tx) || !tx.has_strobe()) {
    ADD_FAILURE() << "vector tx_io2g4_wake_strobe does not decode as a tx with a strobe";
    return {};
  }
  codec::Strobe s = tx.strobe;
  s.frame = nullptr;
  s.frame_len = 0;
  return s;
}

/// The io 2.4 GHz wake-up train of the spec vectors with @p count frames (the short train has 8), its period, main
/// gap and counter as the vectors have them.
/// @param frame the template of a strobe frame; it must outlive the result.
/// @param frame_len bytes at @p frame.
inline codec::Strobe io_strobe(uint16_t count, const uint8_t *frame, uint8_t frame_len) {
  codec::Strobe s = io_long_strobe();
  s.count = count;
  s.frame = frame;
  s.frame_len = frame_len;
  return s;
}

/// A strobe whose period, 976 563 ns, is no whole number of µs, so a µs grid would drift by 0.29 ms over 512 frames:
/// @p count frames, the main frame 1.344 ms after the last one's start, a 2-byte counter at offset 1 counting down
/// to 0 in units of the period. It checks that the schedule stays in ns; no io controller sends this train.
/// @param frame the template of a strobe frame; it must outlive the result.
/// @param frame_len bytes at @p frame.
inline codec::Strobe fractional_period_strobe(uint16_t count, const uint8_t *frame, uint8_t frame_len) {
  codec::Strobe s = io_strobe(count, frame, frame_len);
  s.period_ns = 976563;
  s.main_gap_ns = 1344000;
  s.counter_unit_ns = 976563;
  return s;
}

/// One message read back from a link's byte stream.
struct Wire {
  uint8_t msg_type{0};        ///< The message type.
  uint8_t seq{0};             ///< The message counter (co-processor -> host) or command id.
  std::vector<uint8_t> body;  ///< The body bytes.
};

/// The wire frame (COBS + delimiter) of a message.
inline std::vector<uint8_t> frame(uint8_t msg_type, uint8_t seq, const std::vector<uint8_t> &body = {}) {
  uint8_t wire[codec::MAX_WIRE];
  const size_t n = codec::encode_frame(msg_type, seq, body.data(), body.size(), wire, sizeof(wire));
  return std::vector<uint8_t>(wire, wire + n);
}

/// The wire frame of a message whose body is the encoding of @p fields.
template<class Fields> std::vector<uint8_t> frame_of(bridle::MsgType type, uint8_t seq, const Fields &fields) {
  uint8_t body[codec::MAX_BODY];
  codec::ByteWriter w(body, sizeof(body));
  codec::encode(fields, w);
  return frame(static_cast<uint8_t>(type), seq, std::vector<uint8_t>(body, body + w.size()));
}

/// Every valid message in a byte stream, in order; invalid frames are skipped.
inline std::vector<Wire> read_messages(const std::vector<uint8_t> &stream) {
  std::vector<Wire> out;
  codec::Deframer deframer;
  for (uint8_t byte : stream) {
    if (deframer.feed(byte) == codec::Deframer::Result::MESSAGE) {
      const codec::Message &m = deframer.message();
      out.push_back({m.msg_type, m.seq, std::vector<uint8_t>(m.body, m.body + m.body_len)});
    }
  }
  return out;
}

/// The delimiters a sender wrote in front of each valid message of @p stream, in order (sim::LeadCounter): 1 for each
/// frame of a sender that follows spec §2.2, 0 for one that writes `COBS · 0x00` only.
inline std::vector<size_t> leading_delimiters(const std::vector<uint8_t> &stream) {
  std::vector<size_t> out;
  codec::Deframer deframer;
  sim::LeadCounter leads;
  for (uint8_t byte : stream) {
    leads.feed(byte);
    if (deframer.feed(byte) == codec::Deframer::Result::MESSAGE)
      out.push_back(leads.lead());
  }
  return out;
}

/// The body of a message decoded as @p Fields, for tests that assert on fields.
template<class Fields> bool decode_body(const Wire &w, Fields &out) {
  return codec::decode(w.body.data(), w.body.size(), out);
}

/// The value bytes of the info TLV @p id in the `ready` @p w, or empty when it has none (or @p w is no `ready`).
inline std::vector<uint8_t> ready_info(const Wire &w, bridle::InfoId id) {
  codec::Ready ready;
  if (!decode_body(w, ready))
    return {};
  size_t offset = 0;
  codec::Tlv tlv;
  while (ready.info.next(offset, tlv)) {
    if (tlv.id == static_cast<uint8_t>(id))
      return std::vector<uint8_t>(tlv.value, tlv.value + tlv.len);
  }
  return {};
}

}  // namespace kite::test
