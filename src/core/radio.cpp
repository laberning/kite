/// @file radio.cpp
/// @brief The radio state machine (see the header).
/// @ingroup kite_core

#include "core/radio.h"

#include "core/profile_gfsk.h"
#include "core/time.h"

#include <cassert>
#include <cinttypes>
#include <optional>

namespace kite::core {

using bridle::LogLevel;
using bridle::MsgType;
using bridle::RxAbortReason;

namespace {
/// How long the core waits before asking again when its end-of-frame timer found the port's end signal
/// still unserviced, in µs: a few main-loop passes.
constexpr uint32_t END_RECHECK_US = 1000;
}  // namespace

Radio::Radio(uint8_t index, hal::RadioHal &hal, const Env &env)
    : index_(index),
      hal_(hal),
      env_(env),
      freq_hz_(hal.info().band_min_hz),
      end_timer_(&Radio::end_timeout_thunk, this),
      sync_timer_(&Radio::sync_timeout_thunk, this),
      reading_timer_(&Radio::reading_timeout_thunk, this),
      strobe_(hal, env.platform),
      scan_(env.timers, env.platform, *this) {}

RadioState Radio::state() const {
  if (!config_.configured())
    return RadioState::UNCONFIGURED;
  if (mode_ == Mode::TX)
    return RadioState::TX;
  if (receiving_)
    return RadioState::RECEIVING;
  if (mode_ == Mode::RX)
    return scan_.running() ? RadioState::SCAN : RadioState::RX;
  return RadioState::IDLE;
}

void Radio::reset() {
  strobe_.cancel();
  stop_scan_();
  clear_frame_();
  retune_pending_ = false;
  after_tx_ = AfterTx::AS_REQUESTED;
  rssi_pending_ = false;
  env_.timers.cancel(reading_timer_);
  mode_ = Mode::IDLE;
  hal_.idle();
}

void Radio::reset_to_boot() {
  reset();
  config_ = RadioConfig{};
}

// === Params ===

void Radio::set_profile(bridle::PhyProfile profile) {
  reset();
  config_.profile_set = true;
  config_.profile = profile;
  config_.rx_min_psdu = 0;
  config_.sfd_set = false;  // the profile's params are back to their defaults, and sfd has none
  config_.gfsk = GfskParams{};
  hal_.set_profile(profile);
}

bool Radio::check_gfsk(const GfskParams &wanted, GfskParams &applied) const {
  applied = wanted;
  return hal_.check_gfsk(wanted.modem, applied.modem);
}

void Radio::set_gfsk(const GfskParams &applied) {
  config_.gfsk = applied;
  hal_.set_gfsk(applied.modem);
}

void Radio::set_sfd(uint8_t sfd) {
  config_.sfd_set = true;
  config_.sfd = sfd;
  hal_.set_sfd(sfd);
}

void Radio::set_rx_min_psdu(uint8_t min_psdu) { config_.rx_min_psdu = min_psdu; }

void Radio::set_test_fcs_xor(uint16_t mask) { hal_.set_test_fcs_xor(mask); }

int8_t Radio::set_tx_power(int8_t requested_dbm) {
  config_.tx_power_dbm = hal_.set_tx_power(requested_dbm);
  return config_.tx_power_dbm;
}

// === Commands ===

bool Radio::take_pending_retune_() {
  if (!retune_pending_)
    return false;
  retune_pending_ = false;
  freq_hz_ = pending_freq_hz_;
  return true;
}

// === Scan ===

void Radio::stop_scan_() {
  scan_.end();
  scan_start_pending_ = false;
  if (after_tx_ == AfterTx::SCAN)
    after_tx_ = AfterTx::AS_REQUESTED;
}

void Radio::begin_scan_() {
  mode_ = Mode::RX;
  freq_hz_ = scan_.begin();
  hal_.receive(freq_hz_);
}

void Radio::scan_hop(uint32_t freq_hz) {
  if (freq_hz == freq_hz_)
    return;  // e.g. a one-frequency list: the receiver is already there, and restarting it would lose the frames whose
             // preamble began within its start-up and sync lead (spec §3.1: such a hop does not restart the receiver)
  freq_hz_ = freq_hz;
  hal_.receive(freq_hz_);
}

void Radio::rx_scan(const codec::RxScan &command) {
  scan_.configure(command);  // ends a scan that is running
  scan_start_pending_ = false;
  retune_pending_ = false;  // the scan's own first frequency supersedes an rx_on retune waiting for the frame
  if (mode_ == Mode::TX) {
    after_tx_ = AfterTx::SCAN;
  } else if (receiving_) {
    scan_start_pending_ = true;  // never cut off a frame: finish_reception_() starts the scan
  } else {
    begin_scan_();
  }
}

void Radio::rx_on(uint32_t freq_hz, bool force) {
  stop_scan_();  // also a scan on this very frequency: freq_hz_ is where the chip is
  if (mode_ == Mode::TX || (receiving_ && !force)) {
    if (mode_ == Mode::TX)
      after_tx_ = AfterTx::RX;
    // A newer rx_on replaces the pending retune, and one to the frequency the radio is on cancels it.
    retune_pending_ = freq_hz != freq_hz_;
    pending_freq_hz_ = freq_hz;
    return;
  }
  retune_pending_ = false;
  const bool retune = freq_hz != freq_hz_;
  if (receiving_ && retune)
    abort_reception_(RxAbortReason::FORCED_RETUNE, env_.platform.now_us());
  freq_hz_ = freq_hz;
  if (mode_ == Mode::IDLE) {
    mode_ = Mode::RX;
    hal_.receive(freq_hz_);
  } else if (retune) {
    hal_.receive(freq_hz_);
  }
}

void Radio::idle() {
  stop_scan_();
  if (mode_ == Mode::TX) {
    after_tx_ = AfterTx::IDLE;
    return;
  }
  clear_frame_();  // a frame in progress is dropped without an event
  take_pending_retune_();
  mode_ = Mode::IDLE;
  hal_.idle();
}

void Radio::request_rssi(uint8_t cmd_seq) {
  assert(!rssi_pending_ && (mode_ == Mode::RX));  // the dispatcher answered every other state, and gates commands
  rssi_pending_ = true;  // before the call: a port that can answer at once does so from inside it
  rssi_seq_ = cmd_seq;
  env_.timers.arm(reading_timer_,
                  env_.platform.now_us() + reading::deadline_us(config_.profile, hal_.info().rssi_ready_us));
  hal_.request_rssi();
}

void Radio::reading_timeout_thunk(void *self) { static_cast<Radio *>(self)->on_reading_overdue_(); }

void Radio::on_reading_overdue_() {
  if (!rssi_pending_)
    return;
  on_radio_fault(reading::FAULT_READING_OVERDUE);  // answers the get_rssi with the fault and leaves the radio idle
}

void Radio::on_rssi(int8_t dbm) {
  if (!rssi_pending_)
    return;
  rssi_pending_ = false;
  env_.timers.cancel(reading_timer_);
  env_.queue.reply(MsgType::RSSI, codec::Rssi{rssi_seq_, index_, dbm});
  scan_.on_reading_done();  // a hop the reading held goes on now (spec §3.1: the dwell is extended once)
}

void Radio::tx(uint8_t cmd_seq, const codec::Tx &command) {
  assert(mode_ != Mode::TX && config_.configured());
  stop_scan_();
  const uint32_t now = env_.platform.now_us();
  if (receiving_)
    abort_reception_(RxAbortReason::ABORTED_FOR_TX, now);
  retune_pending_ = false;  // the tx frequency is the current one from here on
  freq_hz_ = command.freq_hz;
  mode_ = Mode::TX;
  after_tx_ = AfterTx::AS_REQUESTED;
  tx_.cmd_seq = cmd_seq;
  tx_.command_us = env_.platform.now_us();
  tx_.then_rx = command.then_rx();

  hal::TxRequest request;  // the main frame; the start is set below
  request.freq_hz = command.freq_hz;
  request.psdu = command.payload;
  request.len = command.payload_len;
  request.preamble_bytes = command.preamble_bytes;
  if (config_.profile == bridle::PhyProfile::GFSK_RAW && request.preamble_bytes == 0)
    request.preamble_bytes = bridle::profile_gfsk_raw::STANDARD_PREAMBLE_BYTES;  // spec §5: 0 = the standard preamble
  request.then_rx = command.then_rx();
  request.cca = command.cca();
  request.cca_threshold_dbm = command.cca_threshold_dbm;
  if (command.has_strobe()) {
    strobe_.start(command.strobe, request, command.at_time() ? std::optional(command.t_main_us) : std::nullopt);
    return;
  }
  // As soon as the radio can be on air (start latency, spec §5), or when the host asked.
  request.start_us = command.at_time() ? command.t_main_us : now + hal_.info().tx_lead_us();
  hal_.transmit(request);
}

// === Receive path ===

void Radio::clear_frame_() {
  env_.timers.cancel(end_timer_);
  env_.timers.cancel(sync_timer_);
  receiving_ = false;
  awaiting_sync_ = false;
  dropped_ = false;
}

void Radio::abort_reception_(RxAbortReason reason, uint32_t t_us) {
  const bool silent = dropped_;  // a short frame is neither reported nor counted as an abort
  clear_frame_();
  if (silent)
    return;
  env_.stats.rx_abort++;
  if ((env_.event_mask & bridle::event_mask::RX_ABORT) != 0) {
    env_.queue.event(MsgType::RX_ABORT, codec::FrameEvent{index_, t_us, frame_freq_hz_, static_cast<uint8_t>(reason)});
  }
}

void Radio::finish_reception_(bool restart_rx) {
  clear_frame_();
  if (scan_start_pending_) {
    scan_start_pending_ = false;
    begin_scan_();  // the frame was not the scan's, so no hold
    return;
  }
  const bool retuned = take_pending_retune_();
  if (scan_.running())
    scan_.on_frame_end();
  // After a normal end the chip keeps listening by itself; only a new frequency, or a chip still
  // stuck in a frame it never finished, needs a fresh receive().
  if (mode_ == Mode::RX && (retuned || restart_rx))
    hal_.receive(freq_hz_);
}

void Radio::on_preamble(uint32_t t_us) {
  if (mode_ != Mode::RX || receiving_)
    return;
  receiving_ = true;
  awaiting_sync_ = true;
  frame_freq_hz_ = freq_hz_;
  env_.timers.arm(sync_timer_, t_us + config_.gfsk.effective_sync_timeout_us());
  if ((env_.event_mask & bridle::event_mask::FRAME_START) != 0) {
    env_.queue.event(MsgType::FRAME_START, codec::FrameEvent{index_, t_us, frame_freq_hz_,
                                                             static_cast<uint8_t>(bridle::FrameStage::PREAMBLE)});
  }
}

void Radio::on_frame_start(uint32_t t_us, uint32_t end_deadline_us, uint8_t psdu_len) {
  // Not receiving: the frame is the port's to count (a radio that left Rx counted what it cut, see tx()). A start while
  // a frame is open is that frame's own start repeated (a `gfsk_raw` chip raises its sync flag in more than one read):
  // a port that sees a second frame calls on_frame_lost() first, so nothing is dropped here.
  if (mode_ != Mode::RX || (receiving_ && !awaiting_sync_))
    return;
  if (!receiving_) {  // no preamble was reported (802.15.4, or a chip that does not see one)
    receiving_ = true;
    frame_freq_hz_ = freq_hz_;
  }
  awaiting_sync_ = false;
  env_.timers.cancel(sync_timer_);
  env_.timers.arm(end_timer_, end_deadline_us);
  if (psdu_len < config_.rx_min_psdu) {  // 0 reports every frame; a gfsk_raw radio passes 0 and holds 0
    dropped_ = true;
    env_.stats.rx_short++;
    return;
  }
  if ((env_.event_mask & bridle::event_mask::FRAME_START) != 0) {
    env_.queue.event(MsgType::FRAME_START,
                     codec::FrameEvent{index_, t_us, frame_freq_hz_, static_cast<uint8_t>(bridle::FrameStage::SYNC)});
  }
}

void Radio::on_frame_end(const hal::RxFrame &frame) {
  // No frame open: the end timer already gave up on it (abort_reception_() counted it) or a command cut it (counted
  // there, or, for `idle`, silent by spec §9); a port reports an end only for a start it reported.
  if (mode_ != Mode::RX || !receiving_)
    return;
  if (dropped_) {  // counted in rx_short at its start; over now, so the hold restarts
    finish_reception_(false);
    return;
  }
  const bool bad = frame.crc == bridle::CrcState::BAD;
  if (bad) {
    env_.stats.rx_crc_err++;
  } else {
    env_.stats.rx_ok++;  // a frame the radio has no check for (gfsk_raw) is delivered as it came
  }
  if (!bad || (env_.event_mask & bridle::event_mask::CRC_ERROR_RX) != 0) {
    codec::Rx rx;
    rx.radio = index_;
    rx.t_us = frame.t_us;
    rx.freq_hz = frame.freq_hz;
    rx.rssi_dbm = frame.rssi_dbm;
    rx.lqi = frame.lqi;
    rx.crc = static_cast<uint8_t>(frame.crc);
    rx.payload = frame.psdu;
    rx.payload_len = frame.len;
    env_.queue.event(MsgType::RX, rx);
    env_.logger.log(LogLevel::INFO, "rx %u B on %" PRIu32 " Hz rssi %d %s", frame.len, frame.freq_hz, frame.rssi_dbm,
                    bad ? "bad fcs" : "ok");
    if (frame.has_end) {  // how long the port took: sets the end-of-frame margin (docs/testing.md)
      env_.logger.log(LogLevel::DEBUG, "rx end %" PRIu32 " us after sync, told %" PRIu32 " us later",
                      frame.end_us - frame.t_us, env_.platform.now_us() - frame.end_us);
    }
  }
  finish_reception_(false);
}

void Radio::on_frame_lost(uint32_t t_us) {
  if (mode_ != Mode::RX)
    return;  // the frame ended with the radio's time in Rx: a command that left it counted what it cut
  const bool was_open = receiving_;
  if (!was_open)
    frame_freq_hz_ = freq_hz_;  // the frame's start was never reported: it was on the frequency the radio listens on
  // The reason is the closest the spec has: the frame did not end as a frame the host can have.
  abort_reception_(RxAbortReason::NO_END_AFTER_SYNC, t_us);
  if (was_open)
    finish_reception_(false);  // a retune or scan the frame held starts now; the receiver is not restarted
}

void Radio::on_rx_abort(uint32_t t_us, uint8_t reason) {
  // No frame open: the abort is for a frame already counted (end timer, command), see on_frame_end().
  if (mode_ != Mode::RX || !receiving_)
    return;
  abort_reception_(static_cast<RxAbortReason>(reason), t_us);
  finish_reception_(true);  // the port gave up inside a frame: make sure it listens afresh
}

void Radio::end_timeout_thunk(void *self) { static_cast<Radio *>(self)->on_end_timeout_(); }
void Radio::sync_timeout_thunk(void *self) { static_cast<Radio *>(self)->on_sync_timeout_(); }

void Radio::on_sync_timeout_() {
  if (!receiving_ || !awaiting_sync_)
    return;
  abort_reception_(RxAbortReason::NO_SYNC_AFTER_PREAMBLE, env_.platform.now_us());
  finish_reception_(true);  // the chip may still be inside a preamble it will never finish: listen afresh
}

void Radio::on_end_timeout_() {
  if (!receiving_)
    return;
  if (hal_.rx_end_pending()) {  // the frame ended in time, the port has not got round to it: wait for it
    env_.timers.arm(end_timer_, env_.platform.now_us() + END_RECHECK_US);
    return;
  }
  abort_reception_(RxAbortReason::NO_END_AFTER_SYNC, env_.platform.now_us());
  finish_reception_(true);  // the chip is still inside the frame it never finished
}

// === Transmit path ===

void Radio::end_transmission_(bool sent) {
  if (after_tx_ == AfterTx::SCAN) {
    after_tx_ = AfterTx::AS_REQUESTED;
    begin_scan_();
    return;
  }
  const bool want_rx = after_tx_ == AfterTx::AS_REQUESTED ? tx_.then_rx : after_tx_ == AfterTx::RX;
  // A frame that went out with `then_rx` left the chip listening on the old frequency (the
  // shortcut); one that never went out (channel busy) left it idle.
  const bool chip_in_rx = sent && tx_.then_rx;
  const bool retuned = take_pending_retune_();
  after_tx_ = AfterTx::AS_REQUESTED;
  if (want_rx) {
    mode_ = Mode::RX;
    if (!chip_in_rx || retuned)
      hal_.receive(freq_hz_);
  } else {
    mode_ = Mode::IDLE;
    if (chip_in_rx)
      hal_.idle();
  }
}

void Radio::on_tx_frame_done(uint32_t start_us, uint32_t end_us) {
  if (mode_ != Mode::TX)
    return;
  uint16_t strobe_sent = 0;
  uint16_t strobe_late = 0;
  if (strobe_.active()) {
    if (strobe_.on_frame_done() == Strobe::Progress::SLOT_DONE)
      return;  // the next frame is on its way; the host hears once, after the main frame
    strobe_sent = strobe_.sent();
    strobe_late = strobe_.late();
  }
  env_.stats.tx_ok++;
  env_.logger.log(LogLevel::DEBUG, "tx on air %" PRIu32 " us after the command, %" PRIu32 " us long",
                  start_us - tx_.command_us,
                  end_us - start_us);  // the spec's start-latency bound (§5), measured on the co-processor's clock
  env_.queue.reply(MsgType::TX_DONE, codec::TxDone{tx_.cmd_seq, index_, start_us, end_us, strobe_sent, strobe_late});
  end_transmission_(true);
}

void Radio::on_tx_busy(int8_t energy_dbm) {
  if (mode_ != Mode::TX)
    return;
  env_.stats.tx_err++;
  strobe_.cancel();  // the check runs before the first frame sent, so nothing of the train went out
  // The level travels as a signed 16-bit value in `detail` (spec §3.2).
  const auto level = static_cast<uint16_t>(static_cast<int16_t>(energy_dbm));
  env_.queue.reply(MsgType::ERROR,
                   codec::Error{tx_.cmd_seq, static_cast<uint8_t>(bridle::ErrorCode::CHANNEL_BUSY), level});
  env_.logger.log(LogLevel::WARN, "channel busy at %d dBm on %" PRIu32 " Hz", energy_dbm, freq_hz_);
  // Nothing went on air: the chip is idle, and listens on freq_hz_ if the host asked for `then_rx`.
  end_transmission_(false);
}

void Radio::on_radio_fault(uint16_t code) {
  env_.stats.tx_err += mode_ == Mode::TX ? 1U : 0U;
  // The fault names the command it ends: the transmission, or the reading the radio cannot take (spec §3.1).
  uint8_t cmd_seq = 0;
  if (mode_ == Mode::TX) {
    cmd_seq = tx_.cmd_seq;
  } else if (rssi_pending_) {
    cmd_seq = rssi_seq_;
  }
  rssi_pending_ = false;
  env_.timers.cancel(reading_timer_);
  env_.queue.reply(MsgType::ERROR, codec::Error{cmd_seq, static_cast<uint8_t>(bridle::ErrorCode::RADIO_FAULT), code});
  env_.logger.log(LogLevel::ERROR, "radio %u fault %u", index_, code);
  // The chip's state is unknown: stop it and leave the radio idle.
  strobe_.cancel();
  if (mode_ == Mode::TX) {
    after_tx_ = AfterTx::IDLE;
    end_transmission_(false);
  }
  idle();
}

}  // namespace kite::core
