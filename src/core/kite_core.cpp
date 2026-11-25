/// @file kite_core.cpp
/// @brief The core (see the header).
/// @ingroup kite_core

#include "core/kite_core.h"

#include "core/critical_section.h"

#include <cassert>

namespace kite::core {

KiteCore::KiteCore(const DeviceInfo &info, hal::PlatformHal &platform)
    : device_(info), platform_(platform), dispatcher_(device_, queue_, stats_, *this, platform_) {}

uint8_t KiteCore::add_radio(hal::RadioHal &radio) {
  if (radio_count_ == MAX_RADIOS)
    return HostLinks::NO_LINK;
  const uint8_t index = radio_count_++;
  radios_[index].emplace(index, radio, Radio::Env{queue_, stats_, timers_, logger_, platform_, event_mask_});
  radio.attach(this, index);
  return index;
}

uint8_t KiteCore::add_link(hal::LinkHal &link) { return links_.add_link(link); }

void KiteCore::start() {
  uint8_t body[MAX_EVENT_BODY];
  const size_t len = dispatcher_.build_ready(0, body, sizeof(body));
  links_.send_boot_ready(body, len);
}

void KiteCore::poll() {
  if (RssiProbe::ENABLED)
    rssi_probe_.pass_started(platform_.now_us());
  links_.poll_rx(dispatcher_);
  links_.pump_tx();
  dispatcher_.service_reboot(links_.drained(), links_.tx_withhold_max_ms());
  if (RssiProbe::ENABLED) {
    // Formatted outside the section: vsnprintf takes about 100 µs, which a section would hold the interrupts for.
    char line[RssiProbe::LINE_MAX + 1];
    if (rssi_probe_.take_line(line, sizeof(line))) {
      const CriticalSection section(platform_);
      logger_.log(bridle::LogLevel::WARN, "%s", line);  // WARN: a release-level build sends it too (spec §3.2)
    }
  }
}

Radio &KiteCore::radio_(uint8_t index) {
  assert(index < radio_count_);  // the dispatcher checked the index (spec §2.2 `no_such_radio`)
  std::optional<Radio> &slot = radios_[index];
  assert(slot.has_value());
  return *slot;
}

const Radio &KiteCore::radio_(uint8_t index) const {
  assert(index < radio_count_);
  const std::optional<Radio> &slot = radios_[index];
  assert(slot.has_value());
  return *slot;
}

// === Questions and params ===

const hal::RadioInfo &KiteCore::info(uint8_t radio) const { return radio_(radio).info(); }
const RadioConfig &KiteCore::config(uint8_t radio) const { return radio_(radio).config(); }
RadioState KiteCore::state(uint8_t radio) const { return radio_(radio).state(); }
bool KiteCore::command_waiting(uint8_t radio) const { return radio_(radio).command_waiting(); }
bool KiteCore::reading_pending() const {
  for (uint8_t i = 0; i < radio_count_; i++) {
    if (radio_(i).reading_pending())
      return true;
  }
  return false;
}

void KiteCore::set_profile(uint8_t radio, bridle::PhyProfile profile) { radio_(radio).set_profile(profile); }
void KiteCore::set_sfd(uint8_t radio, uint8_t sfd) { radio_(radio).set_sfd(sfd); }
void KiteCore::set_rx_min_psdu(uint8_t radio, uint8_t min_psdu) { radio_(radio).set_rx_min_psdu(min_psdu); }
bool KiteCore::check_gfsk(uint8_t radio, const GfskParams &wanted, GfskParams &applied) const {
  return radio_(radio).check_gfsk(wanted, applied);
}
void KiteCore::set_gfsk(uint8_t radio, const GfskParams &applied) { radio_(radio).set_gfsk(applied); }
int8_t KiteCore::set_tx_power(uint8_t radio, int8_t requested_dbm) { return radio_(radio).set_tx_power(requested_dbm); }

void KiteCore::set_test_fcs_xor(uint8_t radio, uint16_t mask) { radio_(radio).set_test_fcs_xor(mask); }

void KiteCore::reset_protocol_state() {
  for (uint8_t i = 0; i < radio_count_; i++)
    radio_(i).reset_to_boot();
  event_mask_ = 0;
}

// === Commands ===

void KiteCore::idle_others_(uint8_t radio) {
  if ((device_.caps & bridle::device_caps::CONCURRENT_RADIOS) != 0)
    return;
  for (uint8_t i = 0; i < radio_count_; i++) {
    if (i != radio)
      radio_(i).idle();
  }
}

void KiteCore::rx_on(uint8_t radio, uint32_t freq_hz, bool force) {
  idle_others_(radio);
  radio_(radio).rx_on(freq_hz, force);
}

void KiteCore::idle(uint8_t radio) { radio_(radio).idle(); }

void KiteCore::tx(uint8_t radio, uint8_t cmd_seq, const codec::Tx &command) {
  idle_others_(radio);
  radio_(radio).tx(cmd_seq, command);
}

void KiteCore::rx_scan(uint8_t radio, const codec::RxScan &command) {
  idle_others_(radio);
  radio_(radio).rx_scan(command);
}

void KiteCore::request_rssi(uint8_t radio, uint8_t cmd_seq) {
  if (RssiProbe::ENABLED)
    rssi_probe_.command_taken();
  radio_(radio).request_rssi(cmd_seq);
}

// === Events from the radios ===

void KiteCore::on_preamble(uint8_t radio, uint32_t t_us) { radio_(radio).on_preamble(t_us); }
void KiteCore::on_frame_start(uint8_t radio, uint32_t t_us, uint32_t end_deadline_us, uint8_t psdu_len) {
  radio_(radio).on_frame_start(t_us, end_deadline_us, psdu_len);
}
void KiteCore::on_frame_end(uint8_t radio, const hal::RxFrame &frame) { radio_(radio).on_frame_end(frame); }
void KiteCore::on_frame_lost(uint8_t radio, uint32_t t_us) { radio_(radio).on_frame_lost(t_us); }
void KiteCore::on_rx_abort(uint8_t radio, uint32_t t_us, uint8_t reason) { radio_(radio).on_rx_abort(t_us, reason); }
void KiteCore::on_tx_frame_done(uint8_t radio, uint32_t start_us, uint32_t end_us) {
  radio_(radio).on_tx_frame_done(start_us, end_us);
}
void KiteCore::on_tx_busy(uint8_t radio, int8_t energy_dbm) { radio_(radio).on_tx_busy(energy_dbm); }
void KiteCore::on_rssi(uint8_t radio, int8_t dbm) {
  radio_(radio).on_rssi(dbm);
  if (RssiProbe::ENABLED)
    rssi_probe_.reply_queued(platform_.now_us());
}
void KiteCore::on_radio_fault(uint8_t radio, uint16_t code) { radio_(radio).on_radio_fault(code); }

}  // namespace kite::core
