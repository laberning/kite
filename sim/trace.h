#pragma once

/// @file trace.h
/// @brief The trace of spec §12.1: one `[bridle]` line per message, so a run can be checked by
/// `bridle-session check` and replayed.
/// @ingroup kite_sim

#include <cstddef>
#include <cstdint>
#include <ostream>

namespace kite::sim {

/// Most hex digits on one trace line (spec §12.1: 128 bytes); a longer message is split.
static constexpr size_t TRACE_PART_HEX_DIGITS = 256;

/// @brief Writes messages in the format of spec §12.1.
///
/// A line is `[bridle] > MS HEX` (host to co-processor) or `[bridle] < MS HEX`, with MS the time in
/// whole milliseconds on the simulator's clock and HEX the decoded message (`msg_type`, `seq`, body
/// and CRC, without COBS and delimiter). A message of more than 128 bytes is split into parts
/// `k/n HEX`, all with the same direction and time. Each line is flushed as it is written, so a
/// trace survives a crashed run.
class Trace {
 public:
  /// A trace written to @p out, which outlives it.
  explicit Trace(std::ostream &out) : out_(out) {}

  /// Writes one message.
  /// @param direction '>' for a message the host sent, '<' for one the co-processor sent.
  /// @param t_us when it was sent or written, in µs on the simulator's clock.
  /// @param decoded the message without COBS: `msg_type`, `seq`, body, CRC.
  void message(char direction, uint64_t t_us, const uint8_t *decoded, size_t len);

 private:
  std::ostream &out_;  ///< Where the lines go.
};

}  // namespace kite::sim
