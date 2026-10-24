/// @file cobs.cpp
/// @brief COBS encoder and decoder, byte-compatible with the reference codec (the Bridle package's `bridle.bridle`).
/// @ingroup kite_codec

#include "core/codec/cobs.h"

namespace kite::codec {

/// The most data bytes a COBS code byte covers; the code 255 means "254 bytes, no zero follows".
static constexpr uint8_t MAX_BLOCK = 254;

size_t cobs_encode(const uint8_t *in, size_t len, uint8_t *out, size_t cap) {
  // The code byte of the current block is written last, once its length is known: code_at is the
  // slot reserved for it, pos the next data slot, code 1 + the data bytes in the block so far.
  size_t code_at = 0;
  size_t pos = 1;
  uint8_t code = 1;
  if (cap == 0)
    return 0;
  for (size_t i = 0; i < len; i++) {
    if (in[i] == 0) {
      // A zero ends the block: it is encoded by the code byte itself, never copied.
      out[code_at] = code;
      code_at = pos++;
      code = 1;
    } else {
      if (pos >= cap)
        return 0;
      out[pos++] = in[i];
      if (++code == MAX_BLOCK + 1) {  // a full block closes without an implied zero
        out[code_at] = code;
        code_at = pos++;
        code = 1;
      }
    }
    if (pos > cap)
      return 0;
  }
  out[code_at] = code;
  return pos;
}

bool cobs_decode(const uint8_t *in, size_t len, uint8_t *out, size_t cap, size_t &out_len) {
  out_len = 0;
  size_t i = 0;
  size_t n = 0;
  while (i < len) {
    const uint8_t code = in[i++];
    // The code byte announces code - 1 data bytes; they must all be inside the frame.
    if (code == 0 || i + code - 1 > len)
      return false;
    for (uint8_t k = 1; k < code; k++) {
      if (in[i] == 0 || n >= cap)
        return false;
      out[n++] = in[i++];
    }
    // A block shorter than the maximum ends with a zero, except the last block of the frame.
    if (code != MAX_BLOCK + 1 && i < len) {
      if (n >= cap)
        return false;
      out[n++] = 0;
    }
  }
  out_len = n;
  return true;
}

}  // namespace kite::codec
