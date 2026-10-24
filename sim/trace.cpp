/// @file trace.cpp
/// @brief The spec §12.1 trace writer (see the header).
/// @ingroup kite_sim

#include "sim/trace.h"

#include <algorithm>
#include <string>

namespace kite::sim {

namespace {

/// @p bytes as lower-case hex.
std::string to_hex(const uint8_t *bytes, size_t len) {
  static const char DIGITS[] = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; i++) {
    out.push_back(DIGITS[bytes[i] >> 4]);
    out.push_back(DIGITS[bytes[i] & 0x0FU]);
  }
  return out;
}

}  // namespace

void Trace::message(char direction, uint64_t t_us, const uint8_t *decoded, size_t len) {
  const std::string hex = to_hex(decoded, len);
  const size_t parts = std::max<size_t>(1, (hex.size() + TRACE_PART_HEX_DIGITS - 1) / TRACE_PART_HEX_DIGITS);
  for (size_t k = 0; k < parts; k++) {
    out_ << "[bridle] " << direction << ' ' << t_us / 1000 << ' ';
    if (parts > 1)
      out_ << k + 1 << '/' << parts << ' ';
    out_ << hex.substr(k * TRACE_PART_HEX_DIGITS, TRACE_PART_HEX_DIGITS) << '\n';
  }
  out_.flush();
}

}  // namespace kite::sim
