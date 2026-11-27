#pragma once

/// @file stats.h
/// @brief The device-scope counters of `stats` (spec §3.2) and their wire order.
/// @ingroup kite_core

#include <cstddef>
#include <cstdint>

namespace kite::core {

/// @brief The counters a host reads with `get_stats`.
///
/// Each field's comment names the one event that increments it; nothing else touches it. The wire
/// order is the `.ksy` `stats` type's, encoded by Stats::encode().
struct Stats {
  uint32_t rx_ok{0};       ///< A frame with a good FCS was received, whether or not its `rx_frame` was queued.
  uint32_t rx_fcs_bad{0};  ///< A frame with a bad FCS was received, whether or not it was reported.
  /// A reception ended without a frame (any `rx_abort` reason, or a frame its port reported lost), whether or not
  /// `event_mask` asks for the event. A frame that `idle` drops has no such reason and is not counted.
  uint32_t rx_abort{0};
  uint32_t rx_overflow{0};  ///< A reception event (`rx_start`, `rx_frame`, `rx_abort`) was dropped: the queue was full.
  uint32_t tx_ok{0};        ///< A `tx` completed and its `tx_done` was queued.
  uint32_t tx_err{0};       ///< A `tx` ended in `error` after it was accepted (`channel_busy`, `radio_fault`).
  /// A frame on a host link had a bad COBS encoding, CRC or length (spec §2.2), or a link's receiver reported input it
  /// lost (hal::LinkHal::take_rx_lost()): a byte it dropped, one the hardware counted and never stored, or a framing,
  /// break or overrun error. Lost input counts once per report, however many bytes it took. A host reset may count:
  /// the host's boot output on the receive line can raise a framing or break error or a frame that fails its CRC.
  uint32_t link_err{0};
  uint32_t log_dropped{0};  ///< A `log` event was dropped to keep room for others (spec §6).
  uint32_t rx_short{0};     ///< A frame below the radio's `rx_min_psdu` was dropped without an event (spec §4).

  /// Number of counters on the wire, `uptime_ms` included.
  static constexpr size_t WIRE_COUNTERS = 10;
  /// Bytes of the counter list in a `stats` body.
  static constexpr size_t WIRE_BYTES = WIRE_COUNTERS * sizeof(uint32_t);

  /// Writes the counters little-endian in the `.ksy` order (rx_ok, rx_fcs_bad, rx_abort,
  /// rx_overflow, tx_ok, tx_err, link_err, uptime_ms, log_dropped, rx_short) to @p out.
  /// @param uptime_ms milliseconds since boot; a time, not a counter, so it is never reset.
  void encode(uint32_t uptime_ms, uint8_t (&out)[WIRE_BYTES]) const;

  /// Zeroes every counter (`get_stats` with `reset_after_read`, after the read).
  void reset() { *this = Stats{}; }
};

}  // namespace kite::core
