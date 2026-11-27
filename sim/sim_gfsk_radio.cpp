/// @file sim_gfsk_radio.cpp
/// @brief The simulated GFSK radio (see the header).
/// @ingroup kite_sim

#include "sim/sim_gfsk_radio.h"

#include "core/profile_gfsk.h"
#include "models/sx1262_gfsk.h"

#include <algorithm>
#include <vector>

namespace kite::sim {

namespace m = models::sx1262;

SimGfskRadio::SimGfskRadio(SimClock &clock, SimAir &air, int air_id)
    : SimRadioBase(clock, air, air_id, m::radio_info(),
                   {m::RX_ON_LATENCY_US, m::POST_TX_SETTLE_US, m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US, 0,
                    m::RAMP_UP_US, m::RSSI_SETTLE_US}) {}

void SimGfskRadio::set_profile(bridle::PhyProfile /*profile*/) {
  idle();  // the core stops the radio before a change of profile too
  config_ = hal::GfskConfig{};
}

bool SimGfskRadio::check_gfsk(const hal::GfskConfig &wanted, hal::GfskConfig &applied) const {
  return m::apply_gfsk(wanted, applied);
}

void SimGfskRadio::set_gfsk(const hal::GfskConfig &applied) { config_ = applied; }

void SimGfskRadio::reset() {
  SimRadioBase::reset();
  config_ = hal::GfskConfig{};
}

int8_t SimGfskRadio::apply_tx_power_(int requested_dbm) { return m::apply_tx_power(requested_dbm); }

void SimGfskRadio::on_abandoned_() {
  cancel_(detect_event_);
  cancel_(capture_event_);
  detected_id_ = 0;
}

// === Receiving ===

void SimGfskRadio::consider_(const SimAir::Frame &frame) {
  if (frame.profile != SimAir::Profile::GFSK || frame.source == air_id_ || mode_ != Mode::RX ||
      frame.freq_hz != freq_hz_ || config_.bitrate_bps == 0 || frame.bitrate_bps != config_.bitrate_bps ||
      locked_id_ != 0 || detected_id_ != 0 || detect_event_ != 0)
    return;
  // The detector needs its bits of preamble after the receiver listens and after the frame started.
  const uint64_t from = std::max({frame.start_us, rx_ready_us_, clock_.now_us()});
  const uint64_t at = from + m::preamble_detect_us(config_.preamble_detect_bits, config_.bitrate_bps);
  if (at > frame.preamble_end_us())
    return;  // tuned in too late: the sync word is not looked for without a preamble before it
  detect_event_ = clock_.at(at, [this, frame] {
    detect_event_ = 0;
    on_detect_(frame);
  });
}

void SimGfskRadio::on_air_start(const SimAir::Frame &frame) { consider_(frame); }

void SimGfskRadio::on_tuned_() {
  for (const SimAir::Frame &frame : air_.frames_on(freq_hz_, clock_.now_us()))
    consider_(frame);
}

void SimGfskRadio::on_detect_(const SimAir::Frame &frame) {
  detected_id_ = frame.id;
  events_->on_preamble(index_, static_cast<uint32_t>(clock_.now_us()));
}

void SimGfskRadio::on_air_sync(const SimAir::Frame &frame) {
  if (detected_id_ != frame.id || locked_id_ != 0 || frame.sync.empty() || frame.sync.size() != config_.sync_len ||
      !std::equal(frame.sync.begin(), frame.sync.end(), config_.sync_word))
    return;
  locked_id_ = frame.id;
  const auto sync_us = static_cast<uint32_t>(frame.sync_us);
  events_->on_frame_start(index_, sync_us,
                          core::gfsk::rx_end_deadline_us(sync_us, config_.rx_capture_bytes, config_.bitrate_bps,
                                                         models::sx1262::RX_END_MARGIN_US),
                          0);  // no length field
  // The chip raises RxDone when `rx_capture_bytes` bytes have arrived after the sync word, whatever the frame holds.
  const uint64_t done = frame.sync_us + core::gfsk::bytes_us(config_.rx_capture_bytes, config_.bitrate_bps);
  capture_event_ = clock_.at(done, [this, frame] {
    capture_event_ = 0;
    on_captured_(frame);
  });
}

void SimGfskRadio::on_captured_(const SimAir::Frame &frame) {
  locked_id_ = 0;
  detected_id_ = 0;
  std::vector<uint8_t> bytes(config_.rx_capture_bytes);
  for (size_t i = 0; i < bytes.size(); i++)
    bytes[i] = frame.byte_after_sync(i);
  if (air_.collided(frame, clock_.now_us()))
    bytes[0] = static_cast<uint8_t>(bytes[0] ^ 0xFFU);  // garbled: another frame was on the frequency
  hal::RxFrame rx;
  rx.t_sync_us = static_cast<uint32_t>(frame.sync_us);
  rx.freq_hz = frame.freq_hz;
  rx.psdu = bytes.data();
  rx.len = config_.rx_capture_bytes;
  rx.rssi_dbm = frame.level_dbm;
  rx.fcs = bridle::FcsState::NOT_CHECKED;
  events_->on_frame_end(index_, rx);
}

void SimGfskRadio::on_air_end(const SimAir::Frame &frame, bool /*collided*/) {
  // A preamble that ended without its sync word leaves the detector idle: a later frame is heard.
  if (detected_id_ == frame.id && locked_id_ == 0)
    detected_id_ = 0;
}

// === Transmitting ===

void SimGfskRadio::begin_tx_(const std::shared_ptr<const PendingTx> &tx) {
  const uint16_t preamble = tx->request.preamble_bytes;
  SimAir::Frame f =
      SimAir::gfsk_frame(tx->request.freq_hz, tx->start_us, config_.bitrate_bps, preamble,
                         std::vector<uint8_t>(config_.sync_word, config_.sync_word + config_.sync_len), tx->psdu);
  send_(tx, f);
}

}  // namespace kite::sim
