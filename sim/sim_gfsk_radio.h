#pragma once

/// @file sim_gfsk_radio.h
/// @brief The simulated SX1262 in GFSK packet mode: RadioHal on a SimAir, with the model's
/// descriptor and timing, preamble detection, sync word matching, a fixed-length capture and no CRC.
/// @ingroup kite_sim

#include "sim/sim_radio_base.h"

#include <cstdint>

namespace kite::sim {

/// @brief The `gfsk_raw` radio of the simulated device.
///
/// It advertises `models::sx1262::radio_info()` and takes its timing from that model, the same
/// constants the port uses, so a measured value changes both.
///
/// **Receiving.** The detector listens for `preamble_detect_bits` of preamble on the tuned frequency,
/// at the configured bit rate. A radio that is listening, or tunes in, with enough preamble left sees
/// that many bit times after it starts listening or after the frame starts, whichever is later, and
/// reports CoreEvents::on_preamble. One that tunes in after the preamble ended never locks onto the
/// frame, as the chip does not. When the frame's sync word then matches the configured one the radio
/// reports CoreEvents::on_frame_start, and `rx_capture_bytes` bytes after the sync word later it reports
/// CoreEvents::on_frame_end with `not_checked`: exactly `rx_capture_bytes` bytes whatever the frame holds, the
/// frame's own bytes and then noise (SimAir::Frame::byte_after_sync()), so a frame shorter than
/// `rx_capture_bytes` is followed by garbage as on the chip, and a longer one is cut. A frame that another
/// overlapped arrives garbled. A preamble whose sync word never comes leaves the detector idle once
/// the frame ends, while the core's sync timeout decides what the host hears.
///
/// **Transmitting** is SimRadioBase's, with the channel check starting at once: it reads the channel
/// after `rx_on_latency_us + RSSI_SETTLE_US` and the frame goes out `RAMP_UP_US` later at the earliest.
class SimGfskRadio final : public SimRadioBase {
 public:
  /// A radio on @p air whose events run on @p clock, identified on the air as @p air_id (0 or more).
  SimGfskRadio(SimClock &clock, SimAir &air, int air_id);

  // === hal::RadioHal ===
  /// A change of profile stops the radio and brings the modem params back to their defaults.
  void set_profile(bridle::PhyProfile profile) override;
  void set_sfd(uint8_t /*sfd*/) override {}  // an 802.15.4 param: the core never sends it to this radio
  [[nodiscard]] bool check_gfsk(const hal::GfskConfig &wanted, hal::GfskConfig &applied) const override;
  void set_gfsk(const hal::GfskConfig &applied) override;

  /// Returns the radio to its state after power-up: idle, no modem params, 0 dBm, nothing pending.
  void reset() override;

  // === SimAir::Receiver ===
  void on_air_start(const SimAir::Frame &frame) override;
  void on_air_sync(const SimAir::Frame &frame) override;
  void on_air_end(const SimAir::Frame &frame, bool collided) override;

 private:
  int8_t apply_tx_power_(int requested_dbm) override;
  void begin_tx_(const std::shared_ptr<const PendingTx> &tx) override;
  void on_tuned_() override;
  void on_abandoned_() override;

  /// Schedules the detection of @p frame's preamble when the detector can hear it: the radio listens
  /// on its frequency at its bit rate, is not locked, and enough preamble is left.
  void consider_(const SimAir::Frame &frame);
  /// The detector fired on @p frame.
  void on_detect_(const SimAir::Frame &frame);
  /// The `rx_capture_bytes` bytes after the sync word of @p frame have been captured.
  void on_captured_(const SimAir::Frame &frame);

  hal::GfskConfig config_;              ///< The modem params as applied; zero fields are not set.
  uint64_t detected_id_{0};             ///< The frame whose preamble was detected, 0 when none.
  SimClock::EventId detect_event_{0};   ///< The pending preamble detection, 0 when none.
  SimClock::EventId capture_event_{0};  ///< The pending end of the capture after a sync word, 0 when none.
};

}  // namespace kite::sim
