#pragma once

/// @file lead_counter.h
/// @brief Counts the delimiters a sender wrote in front of each frame of a byte stream.
/// @ingroup kite_sim

#include "core/codec/frame.h"

#include <cstddef>
#include <cstdint>

namespace kite::sim {

/// @brief Counts the delimiters a sender wrote in front of each frame (spec §2.2; spec §11.1 `frame`, check C12).
///
/// The count is the `0x00` bytes between the end of the previous frame, whose own closing delimiter is not counted, and
/// the first byte of the next: 1 for a sender that follows spec §2.2, 0 for one that writes `COBS · 0x00` only. Feed it
/// every byte of the stream; lead() then holds the count of the frame whose bytes were fed last.
class LeadCounter {
 public:
  /// Takes the next byte of the stream.
  void feed(uint8_t byte) {
    if (byte == codec::DELIMITER) {
      if (in_frame_) {
        in_frame_ = false;
        after_frame_ = true;
        zeros_ = 1;  // the delimiter that closed the frame
      } else {
        zeros_++;
      }
      return;
    }
    if (!in_frame_) {
      in_frame_ = true;
      lead_ = zeros_ - (after_frame_ && zeros_ > 0 ? 1 : 0);
      zeros_ = 0;
    }
  }

  /// The delimiters in front of the frame the last bytes belong to.
  [[nodiscard]] size_t lead() const { return lead_; }

 private:
  /// Consecutive 0x00 bytes just before the current position, the closing delimiter of the last frame included.
  size_t zeros_{0};
  size_t lead_{0};           ///< The delimiters in front of the frame being fed, or of the last one.
  bool in_frame_{false};     ///< The last byte was part of a frame, not a delimiter.
  bool after_frame_{false};  ///< A frame has ended in this stream, so zeros_ starts with its closing delimiter.
};

}  // namespace kite::sim
