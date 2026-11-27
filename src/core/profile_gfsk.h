#pragma once

/// @file profile_gfsk.h
/// @brief The `gfsk_raw` PHY profile as facts every layer shares: the frame layout, airtimes and the
/// timing rules of a reception (spec §4, §5). A frame is a preamble, a sync word and then bytes the
/// host defines, each byte 8 bit times at the radio's bit rate. Nothing here is chip-specific; what a
/// chip can do (bandwidth steps, preamble limits) lives in its model under `src/models/`.
/// @ingroup kite_core

#include <cstdint>

namespace kite::core::gfsk {

/// Bit times in one byte on air.
static constexpr uint64_t BITS_PER_BYTE = 8;
/// Microseconds in a second, for turning a bit rate into time.
static constexpr uint64_t US_PER_S = 1000000;

/// The smallest `preamble_detect_bits`; the profile allows multiples of 8 from 8 to 32 (spec §4).
static constexpr uint8_t PREAMBLE_DETECT_MIN_BITS = 8;
/// The largest `preamble_detect_bits` (spec §4).
static constexpr uint8_t PREAMBLE_DETECT_MAX_BITS = 32;
/// What `sync_timeout_us` 0 means and the largest value accepted: the longest wait for a sync word
/// after a preamble, in µs. Spec §4 asks for at least 1 s, which is longer than the longest preamble a
/// radio sends; the margin keeps a 4096-byte preamble (859 ms at 38.4 kb/s) in one piece.
static constexpr uint32_t SYNC_TIMEOUT_MAX_US = 1100000;

/// The params of a radio the dispatcher may not accept before they are set (spec §4 "Required"), as
/// bits of `RadioConfig::gfsk_set`.
namespace required {
static constexpr uint8_t BITRATE = 1U << 0;           ///< `bitrate_bps`.
static constexpr uint8_t FDEV = 1U << 1;              ///< `fdev_hz`.
static constexpr uint8_t SYNC_WORD = 1U << 2;         ///< `sync_word`.
static constexpr uint8_t RX_CAPTURE_BYTES = 1U << 3;  ///< `rx_capture_bytes`.
/// Every required param.
static constexpr uint8_t ALL = BITRATE | FDEV | SYNC_WORD | RX_CAPTURE_BYTES;
}  // namespace required

/// Air time of @p bytes bytes at @p bitrate_bps, in µs rounded to the nearest (64-bit: a
/// 4096-byte preamble at 4.8 kb/s would overflow 32 bits half way). 0 for a bit rate of 0.
constexpr uint32_t bytes_us(uint32_t bytes, uint32_t bitrate_bps) {
  if (bitrate_bps == 0)
    return 0;
  const uint64_t bits_us = static_cast<uint64_t>(bytes) * BITS_PER_BYTE * US_PER_S;
  return static_cast<uint32_t>((bits_us + bitrate_bps / 2U) / bitrate_bps);
}

/// Air time of a frame of @p preamble_bytes, a sync word of @p sync_bytes and @p payload_bytes after
/// it, in µs. The scenarios' `end_us` (spec §12).
constexpr uint32_t airtime_us(uint32_t preamble_bytes, uint32_t sync_bytes, uint32_t payload_bytes,
                              uint32_t bitrate_bps) {
  return bytes_us(preamble_bytes + sync_bytes + payload_bytes, bitrate_bps);
}

/// When a frame whose sync word ended at @p sync_end_us and which captures @p rx_capture_bytes bytes after it
/// must have ended, given @p margin_us of slack for the radio's end-of-frame signal to be seen: a
/// reception still open after this is aborted. The margin belongs to the chip and its port (how late
/// the end is serviced), not to the profile, so the caller names it.
constexpr uint32_t rx_end_deadline_us(uint32_t sync_end_us, uint8_t rx_capture_bytes, uint32_t bitrate_bps,
                                      uint32_t margin_us) {
  return sync_end_us + bytes_us(rx_capture_bytes, bitrate_bps) + margin_us;
}

/// True when @p bits is a `preamble_detect_bits` the profile allows: 8, 16, 24 or 32.
constexpr bool is_preamble_detect_bits(uint32_t bits) {
  return bits >= PREAMBLE_DETECT_MIN_BITS && bits <= PREAMBLE_DETECT_MAX_BITS && bits % BITS_PER_BYTE == 0;
}

}  // namespace kite::core::gfsk
