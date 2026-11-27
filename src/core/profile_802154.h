#pragma once

/// @file profile_802154.h
/// @brief The IEEE 802.15.4 O-QPSK 250 kb/s PHY as facts every layer shares: byte time, frame
/// layout, airtimes and the channel rule (spec §1, §4, §12). Nothing here is chip-specific.
/// @ingroup kite_core

#include "bridle_protocol.h"

#include <cstdint>

namespace kite::core::ieee802154 {

/// Air time of one byte (2 symbols of 16 µs), in µs.
static constexpr uint32_t BYTE_US = 32;
/// Preamble bytes at the start of a frame.
static constexpr uint32_t PREAMBLE_BYTES = bridle::profile_ieee802154_oqpsk_250k::STANDARD_PREAMBLE_BYTES;
/// SFD bytes after the preamble.
static constexpr uint32_t SFD_BYTES = 1;
/// The SFD of standard 802.15.4 (spec §4 `sfd`, default); a radio uses it until the host sets another.
static constexpr uint8_t DEFAULT_SFD = 0xA7;
/// PHR bytes after the SFD: the length of the PSDU.
static constexpr uint32_t PHR_BYTES = 1;
/// From the first preamble bit to the end of the SFD, in µs: where `rx_start.t_us` and `rx_frame.t_sync_us` sit.
static constexpr uint32_t SYNC_US = (PREAMBLE_BYTES + SFD_BYTES) * BYTE_US;
/// The FCS the radio appends (CRC-16/KERMIT).
static constexpr uint32_t FCS_LEN = 2;
/// The longest PSDU the PHR can announce, FCS included.
static constexpr uint32_t MAX_PSDU = 127;
/// The longest `tx` payload: a maximum PSDU without its FCS.
static constexpr uint32_t MAX_PAYLOAD_BYTES = MAX_PSDU - FCS_LEN;

/// How long after its announced end a frame may take before the reception counts as aborted, in µs
/// (spec §3.2 `rx_abort` reason `no_end_after_sync`). Covers the chip's end-of-frame latency.
static constexpr uint32_t RX_END_MARGIN_US = 200;

/// The lowest 802.15.4 channel of the 2.4 GHz band.
static constexpr uint32_t CHANNEL_MIN = 11;
/// The highest 802.15.4 channel of the 2.4 GHz band.
static constexpr uint32_t CHANNEL_MAX = 26;
/// Centre frequency of channel 11, in Hz.
static constexpr uint32_t CHANNEL_MIN_HZ = 2405000000U;
/// Spacing of channel centres, in Hz.
static constexpr uint32_t CHANNEL_STEP_HZ = 5000000U;

/// Centre frequency of channel @p channel (11..26), in Hz.
constexpr uint32_t channel_centre_hz(uint32_t channel) {
  return CHANNEL_MIN_HZ + (CHANNEL_STEP_HZ * (channel - CHANNEL_MIN));
}

/// True when @p hz is exactly the centre of a channel 11..26: the only frequencies an 802.15.4
/// radio accepts (spec §1).
constexpr bool is_channel_centre(uint32_t hz) {
  const uint32_t max_hz = channel_centre_hz(CHANNEL_MAX);
  return hz >= CHANNEL_MIN_HZ && hz <= max_hz && (hz - CHANNEL_MIN_HZ) % CHANNEL_STEP_HZ == 0;
}

/// Air time of a frame with the standard preamble whose PSDU is @p psdu_len bytes (FCS included),
/// in µs: preamble, SFD, PHR and PSDU at 32 µs each.
constexpr uint32_t airtime_us(uint32_t psdu_len) {
  return (PREAMBLE_BYTES + SFD_BYTES + PHR_BYTES + psdu_len) * BYTE_US;
}

/// Air time of a `tx` payload of @p payload_len bytes, whose FCS the radio appends, in µs.
constexpr uint32_t tx_airtime_us(uint32_t payload_len) { return airtime_us(payload_len + FCS_LEN); }

/// When a frame that announced @p phr_len (PSDU bytes, FCS included) in a PHR received with the
/// SFD ending at @p sfd_end_us must have ended: a reception still open after this is aborted.
constexpr uint32_t rx_end_deadline_us(uint32_t sfd_end_us, uint32_t phr_len) {
  return sfd_end_us + ((PHR_BYTES + phr_len) * BYTE_US) + RX_END_MARGIN_US;
}

}  // namespace kite::core::ieee802154
