#pragma once

/// @file cobs.h
/// @brief Consistent Overhead Byte Stuffing, the Bridle link framing (spec §2.2): a message is sent
/// as `COBS(message) · 0x00`, so the only 0x00 on the wire is the delimiter.
/// @ingroup kite_codec

#include <cstddef>
#include <cstdint>

namespace kite::codec {

/// Encodes @p len bytes into @p out (without the 0x00 delimiter). @return the encoded length, or 0
/// when @p cap is too small. The encoded length is at most len + len / 254 + 1.
size_t cobs_encode(const uint8_t *in, size_t len, uint8_t *out, size_t cap);

/// Decodes one frame (without its delimiter) into @p out. @return false for a zero byte inside the
/// frame, a block that runs past its end, or an output longer than @p cap; @p out_len is then 0.
bool cobs_decode(const uint8_t *in, size_t len, uint8_t *out, size_t cap, size_t &out_len);

}  // namespace kite::codec
