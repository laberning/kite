#pragma once

/// @file core_events.h
/// @brief What a radio port reports to the core: frames arriving, frames received, transmissions
/// finished. The core implements CoreEvents; every RadioHal implementation calls it.
/// @ingroup kite_hal

#include "bridle_protocol.h"

#include <cstdint>

namespace kite::hal {

/// @brief One received frame, as the radio hands it over (spec §3.2 `rx_frame`).
///
/// @ref psdu is only valid during the call that carries it: the core copies it into the event
/// queue before returning.
struct RxFrame {
  uint32_t t_sync_us{0};         ///< SFD or sync word end on the `t_us` clock (spec §3.2 `rx_frame.t_sync_us`).
  uint32_t freq_hz{0};           ///< The frequency the frame arrived on, in Hz.
  const uint8_t *psdu{nullptr};  ///< The frame's bytes (spec §4, profile table): 802.15.4 the PSDU including the
                                 ///< received FCS; gfsk_raw the `rx_capture_bytes` bytes after the sync word.
  uint8_t len{0};                ///< Bytes at @ref psdu: 802.15.4 2..127 (FCS included); gfsk_raw `rx_capture_bytes`.
  int8_t rssi_dbm{0};            ///< Signal strength of the frame, in dBm.
  uint8_t lqi{0};                ///< Link quality as the radio reports it; diagnostic only, 0 when unknown.
  uint32_t end_us{0};  ///< When the radio signalled the end of the frame, on the `t_us` clock (a hardware capture
                       ///< where the port has one); meaningful only when @ref has_end.
  bool has_end{
      false};  ///< The port timestamps frame ends and set @ref end_us; the core then logs how late it was told.
  bridle::FcsState fcs{bridle::FcsState::NOT_CHECKED};  ///< The radio's check of the frame: `ok`/`bad` on a
                                                        ///< profile with an FCS, `not_checked` on gfsk_raw.
};

/// @brief The core's side of the radio interface.
///
/// Callbacks run in the context that observes the event: an interrupt on the nRF52840, the
/// simulator's single thread in tests. They never block. The core answers an event by calling
/// RadioHal from inside the callback (it retunes after a frame, and issues the next strobe frame
/// when one ends), so a port updates its own state first and invokes the callback last. Every
/// callback names the radio by the index given to RadioHal::attach().
class CoreEvents {
 public:
  virtual ~CoreEvents() = default;

  /// A preamble was detected (a `gfsk_raw` radio whose profile lists `rx_start` with stage `preamble`): a frame may
  /// be arriving, but its sync word has not been seen. The core then waits `sync_timeout_us` for on_frame_start() and
  /// aborts the reception when it does not come. Not called by a radio that cannot see a preamble.
  /// @param t_us when the detector fired, on the `t_us` clock.
  virtual void on_preamble(uint8_t radio, uint32_t t_us) = 0;

  /// A frame is arriving: the SFD and the PHR (802.15.4), or the sync word (gfsk_raw), were seen.
  /// @param t_us SFD or sync word end on the `t_us` clock.
  /// @param end_deadline_us when the frame must have ended, on the `t_us` clock: a reception still
  ///        open then is aborted (`no_end_after_sync`). The port computes it from its profile's
  ///        length rule (core::ieee802154::rx_end_deadline_us(), core::gfsk::rx_end_deadline_us()), so
  ///        the core names no profile's airtime.
  /// @param psdu_len the length the PHR announced, FCS included (802.15.4); 0 for a profile whose frames
  ///        carry no length field (`gfsk_raw`). The core decides from it whether to report the frame
  ///        (`rx_min_psdu`), so a port only passes what it read.
  virtual void on_frame_start(uint8_t radio, uint32_t t_us, uint32_t end_deadline_us, uint8_t psdu_len) = 0;

  /// A frame ended: FCS good or bad. Called once per frame the core was told started, unless the
  /// core aborted it by retuning or transmitting, or the port reported it with on_frame_lost().
  virtual void on_frame_end(uint8_t radio, const RxFrame &frame) = 0;

  /// A frame the port saw (it started, or ended) but cannot hand over: its bytes or stamps are gone (the next frame
  /// overwrote the receive buffer before the port could read it) or its end was not seen. The core counts it
  /// (`rx_abort`) and reports it as an `rx_abort` event, so no frame goes unaccounted, and goes on listening: unlike
  /// on_rx_abort() it does not restart the receiver, which may already be inside the next frame. A port calls it
  /// before the on_frame_start() of that next frame.
  /// @param t_us the lost frame's SFD time on the `t_us` clock (a later frame's when the port has no stamp of its own),
  ///        never after the `t_us` of the next frame: a radio's event times never run backwards.
  virtual void on_frame_lost(uint8_t radio, uint32_t t_us) = 0;

  /// The port itself gave up on a reception the core was told started (e.g. an invalid PHR).
  /// @param reason a `bridle::RxAbortReason` value.
  virtual void on_rx_abort(uint8_t radio, uint32_t t_us, uint8_t reason) = 0;

  /// One frame handed to RadioHal::transmit() finished, strobe frame or main frame.
  /// @param start_us when its first preamble bit went on air (the value transmit() asked for, or
  ///        the actual start when the request was already late).
  /// @param end_us when its last bit went on air.
  virtual void on_tx_frame_done(uint8_t radio, uint32_t start_us, uint32_t end_us) = 0;

  /// The clear-channel check of a RadioHal::transmit() failed: nothing was sent.
  /// @param energy_dbm the level measured on the frequency, in dBm.
  virtual void on_tx_busy(uint8_t radio, int8_t energy_dbm) = 0;

  /// The answer to RadioHal::request_rssi(): a reading taken after the request, on the frequency the radio receives on.
  /// @param dbm the level, in dBm.
  virtual void on_rssi(uint8_t radio, int8_t dbm) = 0;

  /// The radio broke in a way the core cannot recover from (reported as `error(radio_fault)`).
  /// @param code a chip-specific code.
  virtual void on_radio_fault(uint8_t radio, uint16_t code) = 0;
};

}  // namespace kite::hal
