#pragma once

/// @file frame.h
/// @brief Bridle message framing (spec §2.2): a link frame is `0x00 · COBS(msg_type · seq · body · crc) · 0x00`, a
/// decoded message of 4..255 bytes and a CRC-16/KERMIT over everything before the CRC.
/// @ingroup kite_codec

#include <cstddef>
#include <cstdint>

namespace kite::codec {

/// The largest decoded message: msg_type, seq, a body of at most 251 bytes, and the CRC.
static constexpr size_t MAX_DECODED = 255;
/// The smallest decoded message: msg_type, seq and the CRC around an empty body.
static constexpr size_t MIN_DECODED = 4;
/// The largest body: everything a decoded message holds besides its 4 bytes of framing.
static constexpr size_t MAX_BODY = MAX_DECODED - MIN_DECODED;
/// The largest frame on the wire: COBS adds at most one byte per 254, plus the leading code byte,
/// plus the 0x00 delimiter that closes it (spec §2.2: "at most 258 bytes between the delimiters").
static constexpr size_t MAX_WIRE = MAX_DECODED + ((MAX_DECODED + 253) / 254) + 1 + 1;
/// The delimiter byte that closes a frame and, from protocol 0.12, starts one (spec §2.2).
static constexpr uint8_t DELIMITER = 0x00;
/// The largest link frame a sender writes: MAX_WIRE and the delimiter in front of it.
static constexpr size_t MAX_LINK_FRAME = MAX_WIRE + 1;

/// @brief One decoded message, as a view: `body` points into the buffer it was parsed from.
struct Message {
  uint8_t msg_type{0};           ///< `msg::MsgType`; 0x01..0x7F host -> co-processor, 0x80..0xFF back.
  uint8_t seq{0};                ///< Host: command id, never 0. Co-processor: message counter (spec §2.2).
  const uint8_t *body{nullptr};  ///< The body bytes, without msg_type, seq or CRC.
  uint8_t body_len{0};           ///< 0..MAX_BODY.
};

/// Parses a decoded (COBS-removed) message: length within 4..255 and a matching CRC.
/// @param decoded the message bytes, CRC included; @p out views into them.
/// @return false for a bad length or CRC, leaving @p out unchanged.
bool parse_message(const uint8_t *decoded, size_t len, Message &out);

/// Builds the wire frame of one message into @p wire, closing delimiter included: `COBS · 0x00`, as every vector's
/// `wire` is. @return its length, or 0 when the body is longer than MAX_BODY or @p cap is too small (MAX_WIRE always
/// suffices).
size_t encode_frame(uint8_t msg_type, uint8_t seq, const uint8_t *body, size_t body_len, uint8_t *wire, size_t cap);

/// Builds the link frame a sender writes: a DELIMITER, then encode_frame()'s bytes (spec §2.2). A noise byte that comes
/// before the frame then ends at the leading delimiter as one dropped frame, and the message itself is read from a
/// boundary. @return its length, or 0 when the body is longer than MAX_BODY or @p cap is too small (MAX_LINK_FRAME
/// always suffices).
size_t encode_link_frame(uint8_t msg_type, uint8_t seq, const uint8_t *body, size_t body_len, uint8_t *wire,
                         size_t cap);

/// @brief Splits the host link's byte stream into messages.
///
/// Feed it every received byte. The link has no other framing, so the deframer resynchronises on
/// the next 0x00 after any garbage: an oversized or corrupted frame costs exactly one message. A leading delimiter
/// (encode_link_frame()) is an empty frame to it, which is no frame and counts nowhere (spec §2.2).
/// A frame longer than MAX_WIRE keeps being consumed (not stored) and is INVALID at its delimiter,
/// so the bytes after it are never misread as the start of a new frame.
class Deframer {
 public:
  /// What one feed() produced.
  enum class Result : uint8_t {
    NONE,     ///< No complete frame yet (or an empty frame between two delimiters).
    MESSAGE,  ///< A delimiter completed a valid frame; message() holds it until the next feed().
    INVALID,  ///< A delimiter completed a frame with a bad COBS encoding, length or CRC (spec §2.2:
              ///< dropped without reply and counted in `stats.link_err`).
  };

  /// Consumes one byte from the link.
  Result feed(uint8_t byte);
  /// The last message; valid only right after feed() returned MESSAGE, until the next feed().
  [[nodiscard]] const Message &message() const { return message_; }
  /// The decoded bytes of message(), CRC included.
  [[nodiscard]] const uint8_t *decoded() const { return decoded_; }
  /// Length of decoded().
  [[nodiscard]] size_t decoded_len() const { return decoded_len_; }

 private:
  uint8_t frame_[MAX_WIRE];       ///< COBS bytes of the frame being received, without delimiter.
  size_t frame_len_{0};           ///< Bytes in frame_.
  bool overflow_{false};          ///< The current frame outgrew frame_; it ends INVALID.
  uint8_t decoded_[MAX_DECODED];  ///< The last frame after COBS decoding; message_ views into it.
  size_t decoded_len_{0};         ///< Bytes in decoded_.
  Message message_{};             ///< The last valid message.
};

}  // namespace kite::codec
