/// @file sim_radio_base.cpp
/// @brief What every simulated radio shares (see the header).
/// @ingroup kite_sim

#include "sim/sim_radio_base.h"

#include "core/time.h"

#include <algorithm>
#include <cassert>

namespace kite::sim {

SimRadioBase::SimRadioBase(SimClock &clock, SimAir &air, int air_id, const hal::RadioInfo &info, const Timing &timing)
    : clock_(clock), air_(air), air_id_(air_id), info_(info), timing_(timing) {
  air_.attach(this);
}

void SimRadioBase::attach(hal::CoreEvents *events, uint8_t index) {
  events_ = events;
  index_ = index;
}

int8_t SimRadioBase::set_tx_power(int8_t requested_dbm) {
  tx_power_dbm_ = apply_tx_power_(requested_dbm);
  return tx_power_dbm_;
}

void SimRadioBase::abandon_() {
  locked_id_ = 0;
  for (SimClock::EventId *id : {&cca_event_, &start_event_, &end_event_, &rssi_event_})
    cancel_(*id);
  on_abandoned_();
}

void SimRadioBase::cancel_(SimClock::EventId &id) {
  if (id != 0)
    clock_.cancel(id);
  id = 0;
}

void SimRadioBase::reset() {
  idle();
  events_ = nullptr;
  tx_power_dbm_ = 0;
}

void SimRadioBase::idle() {
  abandon_();
  rssi_wanted_ = false;
  mode_ = Mode::IDLE;
}

void SimRadioBase::receive(uint32_t freq_hz) {
  abandon_();
  mode_ = Mode::RX;
  freq_hz_ = freq_hz;
  rx_ready_us_ = clock_.now_us() + timing_.rx_on_latency_us;
  on_tuned_();
  schedule_rssi_();
}

void SimRadioBase::request_rssi() {
  rssi_wanted_ = true;
  schedule_rssi_();
}

void SimRadioBase::schedule_rssi_() {
  if (!rssi_wanted_ || mode_ != Mode::RX)
    return;
  cancel_(rssi_event_);
  const uint64_t due = rx_ready_us_ + timing_.rssi_settle_us;
  auto report = [this] {
    rssi_event_ = 0;
    rssi_wanted_ = false;
    events_->on_rssi(index_, air_.energy_dbm(freq_hz_, clock_.now_us()));
  };
  if (due <= clock_.now_us()) {
    report();  // the receiver has listened long enough: the reading is taken now, inside the request
  } else {
    rssi_event_ = clock_.at(due, report);
  }
}

// === Transmitting ===

void SimRadioBase::transmit(const hal::TxRequest &request) {
  assert(events_ != nullptr);
  abandon_();
  rssi_wanted_ = false;
  mode_ = Mode::TX;
  auto tx = std::make_shared<PendingTx>();
  tx->request = request;
  tx->psdu.assign(request.psdu, request.psdu + request.len);
  tx->request.psdu = tx->psdu.data();
  const int32_t ahead_us = core::signed_diff_us(request.start_us, static_cast<uint32_t>(clock_.now_us()));
  tx->start_us = clock_.now_us() + static_cast<uint64_t>(std::max(ahead_us, 0));  // a start that passed is now
  if (!request.cca) {
    schedule_start_(tx);
    return;
  }
  // The check's window starts once the receiver has settled; it ends (and the check reads) not before
  // the turnaround that ends at the frame's start.
  const uint64_t at = std::max(clock_.now_us() + timing_.cca_settle_us + timing_.cca_window_us,
                               tx->start_us - std::min<uint64_t>(tx->start_us, timing_.cca_to_start_us));
  cca_event_ = clock_.at(at, [this, tx] {
    cca_event_ = 0;
    check_channel_(tx);
  });
}

void SimRadioBase::schedule_start_(const std::shared_ptr<const PendingTx> &tx) {
  start_event_ = clock_.at(tx->start_us, [this, tx] {
    start_event_ = 0;
    begin_tx_(tx);
  });
}

void SimRadioBase::check_channel_(const std::shared_ptr<PendingTx> &tx) {
  const uint64_t now = clock_.now_us();
  const int8_t energy =
      air_.peak_energy_dbm(tx->request.freq_hz, now - std::min<uint64_t>(now, timing_.cca_window_us), now);
  if (energy >= tx->request.cca_threshold_dbm) {
    mode_ = Mode::IDLE;
    events_->on_tx_busy(index_, energy);
    return;
  }
  // A radio that has to leave receive for transmit cannot start sooner than its turnaround after the reading.
  tx->start_us = std::max(tx->start_us, clock_.now_us() + timing_.cca_to_start_us);
  schedule_start_(tx);
}

void SimRadioBase::send_(const std::shared_ptr<const PendingTx> &tx, SimAir::Frame frame) {
  frame.source = air_id_;
  frame.freq_hz = tx->request.freq_hz;
  frame.start_us = tx->start_us;
  frame.level_dbm = tx_level_dbm_();
  air_.add_frame(frame);
  const uint64_t end = frame.end_us;
  end_event_ = clock_.at(end, [this, tx, end] {
    end_event_ = 0;
    finish_tx_(*tx, end);
  });
}

void SimRadioBase::finish_tx_(const PendingTx &tx, uint64_t end_us) {
  if (tx.request.then_rx) {
    mode_ = Mode::RX;  // the chip's shortcut: back in RX by itself, listening after its turnaround
    freq_hz_ = tx.request.freq_hz;
    rx_ready_us_ = end_us + timing_.rx_after_tx_us;
    on_tuned_();
  } else {
    mode_ = Mode::IDLE;
  }
  events_->on_tx_frame_done(index_, static_cast<uint32_t>(tx.start_us), static_cast<uint32_t>(end_us));
}

}  // namespace kite::sim
