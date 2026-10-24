/// @file fuzz_codec.cpp
/// @brief libFuzzer target for the codec: arbitrary bytes through the deframer, and every message
/// it accepts through the body codecs. Oracles: nothing crashes or reads out of bounds (ASan and
/// UBSan), and a body that decodes encodes back to the same bytes. Seeded from the spec vectors.
/// @ingroup kite_codec

#include "core/codec/frame.h"
#include "core/codec/messages.h"

#include <cstdlib>
#include <cstring>

using namespace kite::codec;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  Deframer d;
  for (size_t i = 0; i <= size; i++) {
    const uint8_t byte = i < size ? data[i] : 0x00;  // end the input with a delimiter
    if (d.feed(byte) != Deframer::Result::MESSAGE)
      continue;
    const Message &m = d.message();
    visit_body(m.msg_type, m.body, m.body_len, [&](const auto &fields) {
      uint8_t body[MAX_BODY];
      ByteWriter w(body, sizeof(body));
      if (!encode(fields, w) || w.size() != m.body_len || std::memcmp(body, m.body, m.body_len) != 0)
        std::abort();
    });
  }
  return 0;
}
