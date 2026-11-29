#pragma once

/// @file radio_hal.h
/// @brief One radio as the core sees it: what it can do, and the operations the core asks of it.
/// Ports implement it for a chip; the simulator implements it for the host.
/// @ingroup kite_hal

#include "bridle_protocol.h"
#include "hal/core_events.h"

#include <cstdint>

namespace kite::hal {

/// Time the core allows between reading the clock and the port having armed a transmission, in µs:
/// the calls in between (the command handler, the port's own set-up) take a few µs, and a start
/// that has already passed would be sent late.
static constexpr uint32_t TX_ARM_MARGIN_US = 20;

/// @brief The facts about a radio the core needs, and `ready` advertises (spec §4 `radio` info).
///
/// The values are owned by the chip's model (`src/models/`), so the port and the simulator
/// advertise exactly the same radio.
struct RadioInfo {
  bridle::Chip chip{bridle::Chip::NRF52840};  ///< The radio's own chip (the `chip` of its descriptor).
  uint16_t profiles{0};                       ///< `bridle::phy_profiles` bits: the PHY profiles the radio offers.
  uint32_t band_min_hz{0};                    ///< Lowest frequency the radio accepts, in Hz.
  uint32_t band_max_hz{0};                    ///< Highest frequency the radio accepts, in Hz.
  int8_t tx_power_min_dbm{0};                 ///< Lowest TX power step, in dBm.
  int8_t tx_power_max_dbm{0};                 ///< Highest TX power step, in dBm.
  uint8_t max_payload_bytes{0};               ///< Longest `tx` payload in bytes (spec §4; profile table).
  uint32_t caps{0};                           ///< `bridle::radio_caps` bits.
  uint16_t max_preamble_bytes{0};  ///< Longest `tx` preamble the radio sends, in bytes; 0 on a profile with a
                                   ///< fixed preamble (spec §5).
  uint32_t rssi_ready_us{0};       ///< The longest the port needs, from a receiver starting to listening, to take a
                                   ///< `get_rssi` reading, in µs, from the port's own model figures: the most a reading
                                   ///< extends a scan's dwell (spec §3.1); core::reading::deadline_us() adds it.
  uint16_t ramp_up_us{0};          ///< From starting a TX or RX to it being on air or listening, in µs.
  uint16_t strobe_jitter_us{0};    ///< Worst-case error of a timed frame start, in µs; 0 without cap `strobe`.
  uint16_t strobe_min_gap_us{0};  ///< The least gap, in µs, between the end of a strobe frame and the start of the next
                                  ///< that the port keeps on time (spec §4, §5); 0 = the ramp-up is the only limit.

  /// The least time between reading the clock and a TxRequest::start_us the port can still meet:
  /// the ramp-up plus TX_ARM_MARGIN_US.
  [[nodiscard]] uint32_t tx_lead_us() const { return ramp_up_us + TX_ARM_MARGIN_US; }
};

/// @brief The `gfsk_raw` modem params a port programs (spec §4), as the core holds them.
///
/// A params list arrives a TLV at a time, so the core hands the port the whole set after each change
/// and the port may see it incomplete: a field that is still 0 (`bitrate_bps`, `fdev_hz`,
/// `sync_len`, `rx_capture_bytes`) is not set yet. The port validates what it can, remembers the rest, and
/// programs the chip when it next receives or transmits, so no param order matters.
struct GfskConfig {
  /// The longest sync word, in bytes (spec §4 `sync_word`: 1–8 bytes).
  static constexpr uint8_t SYNC_WORD_MAX = 8;
  /// The default `preamble_detect_bits` (spec §4).
  static constexpr uint8_t DEFAULT_PREAMBLE_DETECT_BITS = 8;

  uint32_t bitrate_bps{0};  ///< Bit rate in bit/s (spec §4 `bitrate_bps`); 0 = not set.
  uint32_t fdev_hz{0};      ///< Frequency deviation in Hz (`fdev_hz`); 0 = not set.
  uint32_t rx_bw_hz{0};     ///< Double-sided receive bandwidth in Hz (`rx_bw_hz`); 0 = the radio's own default.
                            ///< In the applied copy: the bandwidth the chip uses, not below the request.
  uint8_t pulse_shape{0};   ///< A `bridle::PulseShape` value (`pulse_shape`); 0 = none.
  uint8_t sync_word[SYNC_WORD_MAX]{};  ///< The sync word, first byte first (`sync_word`); valid up to @ref sync_len.
  uint8_t sync_len{0};                 ///< Bytes in @ref sync_word, 1..8; 0 = not set.
  uint8_t rx_capture_bytes{0};         ///< Bytes captured after the sync word, 1..max_payload_bytes; 0 = not set.
  uint8_t preamble_detect_bits{
      DEFAULT_PREAMBLE_DETECT_BITS};  ///< Preamble bits needed before the sync word is looked for: 8, 16, 24 or 32.
};

/// @brief One frame for RadioHal::transmit().
///
/// The core owns all timing (spec §5): a strobe is a sequence of these requests, and the port
/// starts each one at the time it is given.
struct TxRequest {
  uint32_t freq_hz{0};           ///< Frequency to send on, in Hz.
  const uint8_t *psdu{nullptr};  ///< 802.15.4: the PSDU without FCS, which the radio appends. gfsk_raw: the bytes
                                 ///< after the sync word, as given (spec §4, profile table).
  uint8_t len{0};                ///< Bytes at @ref psdu.
  uint16_t preamble_bytes{0};    ///< Preamble length in bytes. 802.15.4: 0, the standard preamble. gfsk_raw: the
                                 ///< core has already replaced 0 by the profile's standard preamble (spec §5).
  uint32_t start_us{0};          ///< When the first preamble bit goes on air, on the `t_us` clock. The core
                                 ///< keeps it at least RadioInfo::tx_lead_us() in the future, and at most
                                 ///< 1.1 s (spec §5), so one pending timer compare is enough.
  bool then_rx{false};           ///< Return to RX on @ref freq_hz after this frame (main frame only).
  bool cca{false};               ///< Measure the channel right before starting (first frame only).
  int8_t cca_threshold_dbm{0};   ///< With @ref cca: at or above this level, send nothing (CoreEvents::on_tx_busy).
};

/// @brief The operations the core asks of one radio.
///
/// Calls come from the core's main loop, its timer callbacks and the CoreEvents callbacks, inside
/// its critical sections or in interrupt context; they do not block. Results arrive through CoreEvents. A radio is
/// always in exactly one of idle, receiving or transmitting; each call moves it to the state it names.
class RadioHal {
 public:
  virtual ~RadioHal() = default;

  /// What the radio can do; constant for the life of the object.
  [[nodiscard]] virtual const RadioInfo &info() const = 0;

  /// Registers the core's event sink and the index this radio is known by. Called once at boot.
  virtual void attach(CoreEvents *events, uint8_t index) = 0;

  /// Selects the PHY profile and resets its profile params to their defaults (spec §4).
  virtual void set_profile(bridle::PhyProfile profile) = 0;

  /// Sets the 802.15.4 start-of-frame delimiter (param `sfd`).
  virtual void set_sfd(uint8_t sfd) = 0;

  /// Checks the `gfsk_raw` modem params (see GfskConfig) without changing anything: whether the chip can
  /// do every value in @p wanted, including what it would need to program later (spec §4). The core
  /// calls it for every TLV of a `set_params` before it applies any, so a value accepted here must not
  /// fail when the params are programmed.
  /// @param wanted what the host asked for.
  /// @param[out] applied what the chip will use: @p wanted with `rx_bw_hz` replaced by the nearest
  ///        supported bandwidth not below it (spec §4).
  /// @return false when the chip cannot do a value (the core answers `out_of_range`). The default
  ///         offers no `gfsk_raw`.
  [[nodiscard]] virtual bool check_gfsk(const GfskConfig & /*wanted*/, GfskConfig & /*applied*/) const { return false; }

  /// Takes the `gfsk_raw` modem params @p applied, which check_gfsk() produced. Only stores them: it
  /// cannot fail, and the port programs the chip when it next receives or transmits.
  virtual void set_gfsk(const GfskConfig & /*applied*/) {}

  /// Development builds only (spec §4 leaves ids 0x80..0xFF to vendors): the FCS of the next frame
  /// sent is XORed with @p mask, then the mask is cleared; 0 clears it at once. A conformance bench
  /// needs a frame with a bad FCS (spec §11 Q2), which a radio with a hardware FCS cannot send on its
  /// own. The default ignores the mask, for a radio that cannot do it.
  virtual void set_test_fcs_xor(uint16_t /*mask*/) {}

  /// Sets the TX power, clamped and rounded to the radio's steps. @return the applied value in dBm.
  virtual int8_t set_tx_power(int8_t requested_dbm) = 0;

  /// Stops any reception or scan; the radio idles.
  virtual void idle() = 0;

  /// Receives continuously on @p freq_hz. From receiving, this retunes; a frame in progress is
  /// abandoned (the core decides when that is allowed).
  virtual void receive(uint32_t freq_hz) = 0;

  /// True when the radio has already signalled the end of the frame it is receiving but the port has not
  /// handed the frame to the core yet (a port that services its radio from the main loop has such a
  /// window). The core calls it from its end-of-frame timer, in interrupt context, and then waits
  /// instead of aborting: the frame ended in time. A radio that reports ends from an interrupt has no
  /// window and keeps the default.
  [[nodiscard]] virtual bool rx_end_pending() { return false; }

  /// Asks for a fresh reading of the signal level on the frequency the radio receives on (spec §3.1 `get_rssi`).
  /// The reading is taken after this call, with the receiver listening on that frequency: never a value measured
  /// earlier, and never a level that stands for "no reading". When the receiver is still starting (after receive(),
  /// or after a transmission with `then_rx`) the port waits for it first. It answers with CoreEvents::on_rssi(),
  /// from inside this call when it can answer at once, or with CoreEvents::on_radio_fault() when it cannot take a
  /// reading. The radio receives (the dispatcher checked) and the core asks again only after the answer, so at most
  /// one request is open. A receive() that replaces the frequency meanwhile (a scan hop, a retune after a frame)
  /// moves the reading to the new frequency.
  virtual void request_rssi() = 0;

  /// Sends one frame at @p request.start_us. The port copies @p request.psdu before returning: the
  /// core's buffer does not outlive the call. Ends with CoreEvents::on_tx_frame_done, or
  /// on_tx_busy when the clear-channel check failed.
  virtual void transmit(const TxRequest &request) = 0;
};

}  // namespace kite::hal
