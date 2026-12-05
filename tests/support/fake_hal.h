#pragma once

/// @file fake_hal.h
/// @brief Scripted stand-ins for the HAL interfaces, for unit tests of one core module at a time:
/// a radio that records what the core asked of it and lets a test fire its events, a platform with
/// a manual clock, and a link with queues and a write budget.
/// @ingroup kite_tests

#include "core/time.h"
#include "hal/link_hal.h"
#include "hal/platform_hal.h"
#include "hal/radio_hal.h"
#include "models/nrf52840_802154.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

namespace kite::test {

/// @brief A RadioHal that records every call. Tests read the record, and fire events into the
/// core through events().
class FakeRadio : public hal::RadioHal {
 public:
  /// One recorded transmit() call, with the payload copied.
  struct Transmission {
    hal::TxRequest request;        ///< The request as passed; @c psdu points at @ref payload.
    std::vector<uint8_t> payload;  ///< The PSDU bytes.
  };

  /// A radio advertising @p info. The default is the nRF52840 model's descriptor, so a test starts
  /// from the one definition of that radio and changes only the field it is about.
  explicit FakeRadio(const hal::RadioInfo &info = models::nrf52840::radio_info()) : info_(info) {}

  [[nodiscard]] const hal::RadioInfo &info() const override { return info_; }
  [[nodiscard]] bool rx_end_pending() override { return end_pending_; }
  void attach(hal::CoreEvents *events, uint8_t index) override {
    events_ = events;
    index_ = index;
  }
  void set_profile(bridle::PhyProfile profile) override { profile_ = profile; }
  void set_sfd(uint8_t sfd) override { sfd_ = sfd; }
  [[nodiscard]] bool check_gfsk(const hal::GfskConfig &wanted, hal::GfskConfig &applied) const override {
    if (refuse_gfsk_)
      return false;
    applied = wanted;
    applied.rx_bw_hz = wanted.rx_bw_hz == 0 ? 0 : wanted.rx_bw_hz + gfsk_bandwidth_rounding_hz_;
    return true;
  }
  void set_gfsk(const hal::GfskConfig &applied) override { gfsk_requests_.push_back(applied); }
  void set_test_fcs_xor(uint16_t mask) override { test_fcs_xor_ = mask; }
  int8_t set_tx_power(int8_t requested_dbm) override {
    requested_power_dbm_ = requested_dbm;
    return applied_power_dbm_;
  }
  void idle() override {
    receiving_ = false;
    idle_calls_++;
  }
  void receive(uint32_t freq_hz) override {
    receiving_ = true;
    freq_hz_ = freq_hz;
    receive_freqs_.push_back(freq_hz);
  }
  /// Records the request and, unless a test holds it, answers at once with @ref rssi_dbm_ as a port that can does.
  void request_rssi() override {
    rssi_requests_++;
    if (!hold_rssi_)
      answer_rssi();
  }
  void transmit(const hal::TxRequest &request) override {
    Transmission t;
    t.request = request;
    t.payload.assign(request.psdu, request.psdu + request.len);
    t.request.psdu = nullptr;
    transmissions_.push_back(std::move(t));
    receiving_ = false;
  }

  /// Plays the port's answer to the open request: the reading @ref rssi_dbm_, to @ref reading_sink when a test
  /// drives a core object directly, else to the attached core.
  void answer_rssi() {
    if (reading_sink)
      reading_sink(rssi_dbm_);
    else
      events_->on_rssi(index_, rssi_dbm_);
  }

  /// The core's event sink, once attached; tests call its on_* methods to play the radio.
  [[nodiscard]] hal::CoreEvents *events() const { return events_; }
  /// The index given to attach().
  [[nodiscard]] uint8_t index() const { return index_; }

  bool receiving_{false};                    ///< True between receive() and idle()/transmit().
  uint32_t freq_hz_{0};                      ///< The frequency of the last receive().
  bool end_pending_{false};                  ///< What rx_end_pending() answers: the port has an unserviced end signal.
  std::vector<uint32_t> receive_freqs_;      ///< Every receive() in order.
  std::vector<Transmission> transmissions_;  ///< Every transmit() in order.
  int idle_calls_{0};                        ///< How many times idle() was called.
  bridle::PhyProfile profile_{bridle::PhyProfile::IEEE802154_OQPSK_250K};  ///< Last set_profile().
  uint16_t test_fcs_xor_{0};                                               ///< Last set_test_fcs_xor().
  uint8_t sfd_{0};                                                         ///< Last set_sfd().
  std::vector<hal::GfskConfig> gfsk_requests_;                             ///< Every set_gfsk() call in order.
  bool refuse_gfsk_{false};  ///< check_gfsk() answers false while a test sets this.
  uint32_t gfsk_bandwidth_rounding_hz_{
      0};                          ///< What check_gfsk() adds to the requested bandwidth, as a chip's step would.
  int8_t requested_power_dbm_{0};  ///< Last set_tx_power() request.
  int8_t applied_power_dbm_{0};    ///< What set_tx_power() answers; a test sets it.
  int8_t rssi_dbm_{-60};           ///< The reading answer_rssi() reports.
  int rssi_requests_{0};           ///< How many times request_rssi() was called.
  std::function<void(int8_t)>
      reading_sink;        ///< Where answer_rssi() sends the reading, if the test has no attached core.
  bool hold_rssi_{false};  ///< request_rssi() does not answer while a test sets this: the test calls answer_rssi().

 private:
  hal::RadioInfo info_;               ///< Advertised facts.
  hal::CoreEvents *events_{nullptr};  ///< Set by attach().
  uint8_t index_{0};                  ///< Set by attach().
};

/// @brief A PlatformHal with a manual clock. time only moves through advance()/set_now(); the
/// single alarm fires from advance() at exactly its time, in order, as the hardware would.
class FakePlatform : public hal::PlatformHal {
 public:
  uint32_t now_us() override { return now_; }
  uint32_t uptime_ms() override { return uptime_ms_; }
  void call_at(uint32_t at_us, hal::AlarmFn fn, void *context) override {
    armed_ = true;
    alarm_at_ = at_us;
    alarm_fn_ = fn;
    alarm_context_ = context;
    arm_calls_++;
  }
  void cancel_call() override { armed_ = false; }
  bridle::ResetCause reset_cause() override { return reset_cause_; }
  void soft_reset() override { soft_resets_++; }
  void enter_bootloader() override { bootloader_entries_++; }
  void enter_loader() override { loader_entries_++; }
  uint32_t enter_critical() override {
    if (critical_depth_ == 0)
      outermost_sections_++;
    critical_depth_++;
    max_critical_depth_ = critical_depth_ > max_critical_depth_ ? critical_depth_ : max_critical_depth_;
    return critical_depth_;
  }
  void exit_critical(uint32_t token) override {
    // Sections must nest: the token is the depth the matching enter returned.
    exits_in_order_ = exits_in_order_ && token == critical_depth_;
    critical_depth_--;
  }

  /// Moves the clock to @p target_us, firing the alarm (and any alarm it re-arms) that falls due on
  /// the way, with the clock at the alarm's time while its function runs.
  void advance_to(uint32_t target_us) {
    while (armed_ && core::is_at_or_after(target_us, alarm_at_)) {
      if (core::is_before(now_, alarm_at_))
        now_ = alarm_at_;
      armed_ = false;
      alarm_fn_(alarm_context_);
    }
    now_ = target_us;
  }
  /// Moves the clock forward by @p delta_us, as advance_to().
  void advance(uint32_t delta_us) { advance_to(now_ + delta_us); }

  uint32_t now_{0};                                               ///< The clock, in µs.
  uint32_t uptime_ms_{0};                                         ///< What uptime_ms() reports.
  bool armed_{false};                                             ///< An alarm is pending.
  uint32_t alarm_at_{0};                                          ///< When the pending alarm is due.
  int arm_calls_{0};                                              ///< How many times call_at() was called.
  bridle::ResetCause reset_cause_{bridle::ResetCause::POWER_ON};  ///< What reset_cause() reports.
  int soft_resets_{0};                                            ///< soft_reset() calls.
  int bootloader_entries_{0};                                     ///< enter_bootloader() calls.
  int loader_entries_{0};                                         ///< enter_loader() calls.
  uint32_t critical_depth_{0};                                    ///< Current nesting of critical sections.
  uint32_t max_critical_depth_{0};                                ///< Deepest nesting seen.
  uint32_t outermost_sections_{0};  ///< How many times a section was entered from outside any.
  bool exits_in_order_{true};       ///< Every exit matched the latest enter.

 private:
  hal::AlarmFn alarm_fn_{nullptr};  ///< Pending alarm's function.
  void *alarm_context_{nullptr};    ///< Pending alarm's argument.
};

/// @brief A LinkHal over two byte queues. Tests inject what the host sends and read what the core
/// wrote; a write budget makes the link accept only a few bytes per pass, like a slow or stalled host.
class FakeLink : public hal::LinkHal {
 public:
  size_t read(uint8_t *buffer, size_t capacity) override {
    size_t n = 0;
    while (n < capacity && !to_core_.empty()) {
      buffer[n++] = to_core_.front();
      to_core_.pop_front();
    }
    return n;
  }
  size_t write(const uint8_t *data, size_t length) override {
    const size_t n = length < write_budget_ ? length : write_budget_;
    from_core_.insert(from_core_.end(), data, data + n);
    write_budget_ -= n;
    return n;
  }

  bool take_opened() override {
    const bool opened = opened_;
    opened_ = false;
    return opened;
  }

  bool take_closed() override {
    const bool closed = closed_;
    closed_ = false;
    return closed;
  }

  [[nodiscard]] bool tx_idle() const override { return !tx_busy_; }

  [[nodiscard]] bool serves_loader() const override { return serves_loader_; }
  /// Sets what serves_loader() reports: whether the loader answers on this link (a UART yes, a USB port no).
  void set_serves_loader(bool serves) { serves_loader_ = serves; }

  uint32_t take_rx_lost() override {
    const uint32_t lost = rx_lost_;
    rx_lost_ = 0;
    return lost;
  }
  /// Makes the next take_rx_lost() answer @p count, as a receiver that lost input does.
  void lose_input(uint32_t count) { rx_lost_ += count; }

  /// Makes tx_idle() false (@p busy) or true: the transmitter still holds bytes write() took.
  void set_tx_busy(bool busy) { tx_busy_ = busy; }

  [[nodiscard]] uint32_t tx_withhold_max_ms() const override { return withhold_ms_; }
  /// Sets what tx_withhold_max_ms() reports, as a USB link that waits out the host's open does. The fake itself
  /// withholds nothing: a test holds bytes back with set_write_budget() for as long as it likes.
  void set_tx_withhold_max_ms(uint32_t ms) { withhold_ms_ = ms; }

  /// Makes the next take_opened() true, as a host opening the port does.
  void host_opens() { opened_ = true; }
  /// Makes the next take_closed() true, as a host closing the port does.
  void host_closes() { closed_ = true; }

  /// Queues bytes for the core to read.
  void inject(const std::vector<uint8_t> &bytes) { to_core_.insert(to_core_.end(), bytes.begin(), bytes.end()); }
  /// Lets the link accept @p bytes more in total (until the budget is spent, then 0 per write).
  void set_write_budget(size_t bytes) { write_budget_ = bytes; }
  /// Accepts everything from now on.
  void unlimited() { write_budget_ = SIZE_MAX; }

  std::deque<uint8_t> to_core_;     ///< Bytes the core has not read yet.
  std::vector<uint8_t> from_core_;  ///< Every byte the core wrote, in order.

 private:
  uint32_t rx_lost_{0};            ///< What the next take_rx_lost() answers.
  size_t write_budget_{SIZE_MAX};  ///< Bytes the link still accepts.
  bool opened_{false};             ///< A host opened the link since take_opened() last said so.
  bool closed_{false};             ///< A host closed the link since take_closed() last said so.
  bool tx_busy_{false};            ///< The transmitter holds bytes (tx_idle() is false).
  bool serves_loader_{false};      ///< What serves_loader() answers.
  uint32_t withhold_ms_{0};        ///< What tx_withhold_max_ms() reports.
};

}  // namespace kite::test
