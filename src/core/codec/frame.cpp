/// @file frame.cpp
/// @brief Message framing: CRC and length checks around COBS, and the streaming deframer.
/// @ingroup kite_codec

#include "core/codec/frame.h"

#include "core/codec/byte_io.h"
#include "core/codec/cobs.h"
#include "core/codec/crc16.h"

#include <cstring>

namespace kite::codec {

bool parse_message(const uint8_t *decoded, size_t len, Message &out) {
  if (len < MIN_DECODED || len > MAX_DECODED)
    return false;
  // The CRC trails the message, little-endian like every other field (spec §2.2).
  const auto crc = static_cast<uint16_t>(decoded[len - 2] | (decoded[len - 1] << BITS_PER_BYTE));
  if (crc16_kermit(decoded, len - 2) != crc)
    return false;
  out.msg_type = decoded[0];
  out.seq = decoded[1];
  out.body = decoded + 2;
  out.body_len = static_cast<uint8_t>(len - MIN_DECODED);
  return true;
}

size_t encode_frame(uint8_t msg_type, uint8_t seq, const uint8_t *body, size_t body_len, uint8_t *wire, size_t cap) {
  if (body_len > MAX_BODY)
    return 0;
  uint8_t decoded[MAX_DECODED];
  decoded[0] = msg_type;
  decoded[1] = seq;
  if (body_len != 0)
    std::memcpy(decoded + 2, body, body_len);
  const uint16_t crc = crc16_kermit(decoded, body_len + 2);
  decoded[body_len + 2] = static_cast<uint8_t>(crc);
  decoded[body_len + 3] = static_cast<uint8_t>(crc >> BITS_PER_BYTE);
  if (cap == 0)
    return 0;
  // Keep the last byte of @p cap for the delimiter.
  const size_t n = cobs_encode(decoded, body_len + MIN_DECODED, wire, cap - 1);
  if (n == 0)
    return 0;
  wire[n] = DELIMITER;
  return n + 1;
}

size_t encode_link_frame(uint8_t msg_type, uint8_t seq, const uint8_t *body, size_t body_len, uint8_t *wire,
                         size_t cap) {
  if (cap == 0)
    return 0;
  const size_t n = encode_frame(msg_type, seq, body, body_len, wire + 1, cap - 1);
  if (n == 0)
    return 0;
  wire[0] = DELIMITER;
  return n + 1;
}

Deframer::Result Deframer::feed(uint8_t byte) {
  if (byte != DELIMITER) {
    // An oversized frame is swallowed up to its delimiter rather than cut, so what follows it
    // still parses from a frame boundary.
    if (frame_len_ < sizeof(frame_)) {
      frame_[frame_len_++] = byte;
    } else {
      overflow_ = true;
    }
    return Result::NONE;
  }
  const size_t len = frame_len_;
  const bool overflow = overflow_;
  frame_len_ = 0;
  overflow_ = false;
  if (len == 0)
    return Result::NONE;  // back-to-back delimiters, a leading one included, carry no frame (spec §2.2)
  if (overflow || !cobs_decode(frame_, len, decoded_, sizeof(decoded_), decoded_len_) ||
      !parse_message(decoded_, decoded_len_, message_))
    return Result::INVALID;
  return Result::MESSAGE;
}

}  // namespace kite::codec
