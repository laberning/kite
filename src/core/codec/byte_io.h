#pragma once

/// @file byte_io.h
/// @brief Little-endian readers and writers over caller-owned buffers (spec §2.2: every
/// multi-byte field is little-endian). No allocation: a read past the end, or a write past the
/// capacity, sets a sticky error instead.
/// @ingroup kite_codec

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace kite::codec {

/// Shift per byte in the little-endian helpers and CRC.
static constexpr unsigned BITS_PER_BYTE = 8;

/// @brief Sequential little-endian reader over a caller-owned byte range.
///
/// After any failed read ok() is false and every further read returns 0 (or nullptr), so a decoder
/// can read a whole layout field by field and check once at the end instead of after every field.
/// The reader never copies: bytes() hands out views into the original buffer.
class ByteReader {
 public:
  /// Reads from @p len bytes at @p data; the buffer must outlive the reader and every view it returns.
  ByteReader(const uint8_t *data, size_t len) : data_(data), len_(len) {}

  /// The next byte, or 0 once the reader has failed.
  uint8_t u8() { return static_cast<uint8_t>(uint_le_(1)); }
  /// The next 2 bytes as a little-endian u16, or 0 once the reader has failed.
  uint16_t u16() { return static_cast<uint16_t>(uint_le_(2)); }
  /// The next 4 bytes as a little-endian u32, or 0 once the reader has failed.
  uint32_t u32() { return uint_le_(4); }
  /// The next byte as two's-complement s8 (dBm fields).
  int8_t s8() { return static_cast<int8_t>(u8()); }
  /// The next 2 bytes as a little-endian two's-complement s16.
  int16_t s16() { return static_cast<int16_t>(u16()); }

  /// A view of the next @p n bytes, or nullptr (and !ok()) when fewer remain.
  const uint8_t *bytes(size_t n) {
    if (!take_(n))
      return nullptr;
    return data_ + pos_ - n;
  }

  /// Bytes not yet read; 0 once the reader has failed, so a failed reader never yields a tail.
  [[nodiscard]] size_t remaining() const { return ok_ ? len_ - pos_ : 0; }
  /// False once any read ran past the end.
  [[nodiscard]] bool ok() const { return ok_; }
  /// True when every byte was read and nothing failed: the layout matched the body exactly.
  [[nodiscard]] bool done() const { return ok_ && pos_ == len_; }

 private:
  /// Advances past @p n bytes, or fails the reader (sticky) when fewer remain.
  bool take_(size_t n) {
    // `len_ - pos_ < n` rather than `pos_ + n > len_`: n comes from the wire and could overflow.
    if (!ok_ || len_ - pos_ < n) {
      ok_ = false;
      return false;
    }
    pos_ += n;
    return true;
  }

  /// Reads an @p n-byte (n <= 4) little-endian unsigned value.
  uint32_t uint_le_(size_t n) {
    if (!take_(n))
      return 0;
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++)
      v |= static_cast<uint32_t>(data_[pos_ - n + i]) << (BITS_PER_BYTE * i);
    return v;
  }

  const uint8_t *data_;  ///< Start of the buffer being read.
  size_t len_;           ///< Length of the buffer.
  size_t pos_{0};        ///< Offset of the next byte to read.
  bool ok_{true};        ///< Sticky: false after the first read past the end.
};

/// @brief Sequential little-endian writer into a caller-owned buffer.
///
/// Mirrors ByteReader: once a write would not fit, ok() turns false and every further write is a
/// no-op, so an encoder writes the whole layout and checks once. A failed write never writes a
/// partial field.
class ByteWriter {
 public:
  /// Writes into @p out, at most @p cap bytes.
  ByteWriter(uint8_t *out, size_t cap) : out_(out), cap_(cap) {}

  /// Appends one byte.
  void u8(uint8_t v) { uint_le_(v, 1); }
  /// Appends a little-endian u16.
  void u16(uint16_t v) { uint_le_(v, 2); }
  /// Appends a little-endian u32.
  void u32(uint32_t v) { uint_le_(v, 4); }
  /// Appends a two's-complement s8.
  void s8(int8_t v) { u8(static_cast<uint8_t>(v)); }
  /// Appends a little-endian two's-complement s16.
  void s16(int16_t v) { u16(static_cast<uint16_t>(v)); }

  /// Appends @p n bytes from @p data; @p data may be nullptr when @p n is 0 (an empty view).
  void bytes(const uint8_t *data, size_t n) {
    if (!room_(n))
      return;
    if (n != 0)  // memcpy with a null source is undefined even for 0 bytes
      std::memcpy(out_ + len_, data, n);
    len_ += n;
  }

  /// Bytes written so far.
  [[nodiscard]] size_t size() const { return len_; }
  /// False once any write would not have fit.
  [[nodiscard]] bool ok() const { return ok_; }

 private:
  /// True when @p n more bytes fit; otherwise fails the writer (sticky).
  bool room_(size_t n) {
    if (!ok_ || cap_ - len_ < n)
      ok_ = false;
    return ok_;
  }

  /// Appends the low @p n bytes (n <= 4) of @p v, least significant first.
  void uint_le_(uint32_t v, size_t n) {
    if (!room_(n))
      return;
    for (size_t i = 0; i < n; i++)
      out_[len_ + i] = static_cast<uint8_t>(v >> (BITS_PER_BYTE * i));
    len_ += n;
  }

  uint8_t *out_;   ///< Start of the output buffer.
  size_t cap_;     ///< Capacity of the output buffer.
  size_t len_{0};  ///< Bytes written so far.
  bool ok_{true};  ///< Sticky: false after the first write that did not fit.
};

}  // namespace kite::codec
