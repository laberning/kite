/// @file sim_radio.cpp
/// @brief The simulated 802.15.4 radio (see the header).
/// @ingroup kite_sim

#include "sim/sim_radio.h"

#include "core/profile_802154.h"
#include "models/nrf52840_802154.h"

#include <algorithm>

namespace kite::sim {

namespace p = core::ieee802154;

SimRadio::SimRadio(SimClock &clock, SimAir &air, int air_id)
    : SimRadioBase(
          clock, air, air_id, models::nrf52840::radio_info(),
          {models::nrf52840::radio_info().ramp_up_us, models::nrf52840::radio_info().ramp_up_us,
           models::nrf52840::RAMP_UP_US + models::nrf52840::ED_SETTLE_US, models::nrf52840::ED_WINDOW_US,
           models::nrf52840::CCA_DECISION_US + models::nrf52840::RAMP_UP_US, models::nrf52840::RSSI_SETTLE_US}) {}

void SimRadio::set_profile(bridle::PhyProfile /*profile*/) {
  // The only profile is 802.15.4; a change of profile stops the radio, as the core does before it.
  idle();
}

int8_t SimRadio::apply_tx_power_(int requested_dbm) { return models::nrf52840::apply_tx_power(requested_dbm).dbm; }

void SimRadio::reset() {
  SimRadioBase::reset();
  sfd_ = core::ieee802154::DEFAULT_SFD;
  fcs_xor_ = 0;
}

// === Receiving ===

void SimRadio::on_air_sync(const SimAir::Frame &frame) {
  if (frame.profile != SimAir::Profile::IEEE802154 || frame.source == air_id_ || mode_ != Mode::RX || locked_id_ != 0 ||
      frame.freq_hz != freq_hz_ || frame.sfd != sfd_)
    return;
  // The receiver must have been listening for RX_SYNC_LEAD_US before the SFD ended, or it cannot have
  // synchronised on the preamble (the chip needs about that much of it).
  if (rx_ready_us_ + models::nrf52840::RX_SYNC_LEAD_US > frame.sync_us)
    return;
  locked_id_ = frame.id;
  const auto sync_us = static_cast<uint32_t>(frame.sync_us);
  events_->on_frame_start(index_, sync_us, core::ieee802154::rx_end_deadline_us(sync_us, frame.announced_len),
                          frame.announced_len);
}

void SimRadio::on_air_end(const SimAir::Frame &frame, bool collided) {
  if (locked_id_ != frame.id)
    return;
  locked_id_ = 0;
  if (frame.truncated())
    return;  // no END from the chip: the core's timeout reports it
  std::vector<uint8_t> psdu = frame.psdu;
  if (collided)
    psdu[0] = static_cast<uint8_t>(psdu[0] ^ 0xFFU);  // garbled: the FCS check then fails
  hal::RxFrame rx;
  rx.t_sync_us = static_cast<uint32_t>(frame.sync_us);
  rx.freq_hz = frame.freq_hz;
  rx.psdu = psdu.data();
  rx.len = static_cast<uint8_t>(psdu.size());
  rx.rssi_dbm = frame.level_dbm;
  rx.lqi = static_cast<uint8_t>(std::clamp((frame.level_dbm + 100) * 4, 0, 255));
  rx.fcs = SimAir::fcs_ok(psdu) ? bridle::FcsState::OK : bridle::FcsState::BAD;
  events_->on_frame_end(index_, rx);
}

// === Transmitting ===

void SimRadio::begin_tx_(const std::shared_ptr<const PendingTx> &tx) {
  const uint32_t preamble = tx->request.preamble_bytes != 0 ? tx->request.preamble_bytes : p::PREAMBLE_BYTES;
  SimAir::Frame f;
  f.sync_us = tx->start_us + (preamble + p::SFD_BYTES) * p::BYTE_US;
  f.psdu = SimAir::with_fcs(tx->psdu, fcs_xor_ != 0);  // the chip appends the FCS; the development param spoils it
  fcs_xor_ = 0;
  f.announced_len = static_cast<uint8_t>(f.psdu.size());
  f.end_us = f.sync_us + (p::PHR_BYTES + f.psdu.size()) * p::BYTE_US;
  f.sfd = sfd_;
  send_(tx, f);
}

}  // namespace kite::sim
