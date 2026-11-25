#pragma once

/// @file fake_core.h
/// @brief A recording RadioCommands for the dispatcher tests: it answers the dispatcher's questions
/// from fields a test sets, and records every validated command handed to it.
/// @ingroup kite_tests

#include "core/core_commands.h"
#include "core/event_queue.h"
#include "models/nrf52840_802154.h"

#include <functional>
#include <string>
#include <vector>

namespace kite::test {

/// @brief Two-radio-capable stand-in for the core. Radio 0 is the nRF52840 model's; add more with
/// add_radio().
class FakeCore : public core::RadioCommands {
 public:
  /// A core with radio 0, the nRF52840 model's.
  FakeCore() { add_radio(models::nrf52840::radio_info()); }

  /// Adds a radio advertising @p info, unconfigured and idle.
  void add_radio(const hal::RadioInfo &info) {
    infos.push_back(info);
    configs.emplace_back();
    states.push_back(core::RadioState::UNCONFIGURED);
    waiting.push_back(false);
  }

  /// Makes radio @p r configured (802.15.4, SFD 0x56) and idle.
  void configure(uint8_t r) {
    configs[r].profile_set = true;
    configs[r].profile = bridle::PhyProfile::IEEE802154_OQPSK_250K;
    configs[r].sfd_set = true;
    configs[r].sfd = 0x56;
    states[r] = core::RadioState::IDLE;
  }

  [[nodiscard]] uint8_t radio_count() const override { return static_cast<uint8_t>(infos.size()); }
  [[nodiscard]] const hal::RadioInfo &info(uint8_t r) const override { return infos[r]; }
  [[nodiscard]] const core::RadioConfig &config(uint8_t r) const override { return configs[r]; }
  [[nodiscard]] core::RadioState state(uint8_t r) const override { return states[r]; }
  [[nodiscard]] bool command_waiting(uint8_t r) const override { return waiting[r]; }
  [[nodiscard]] bool reading_pending() const override { return reading_open; }
  [[nodiscard]] uint8_t event_mask() const override { return mask; }

  void set_profile(uint8_t r, bridle::PhyProfile p) override {
    configs[r].profile_set = true;
    configs[r].profile = p;
    configs[r].sfd_set = false;
    configs[r].rx_min_psdu = 0;
    calls.push_back("set_profile " + std::to_string(r) + " " + std::to_string(static_cast<int>(p)));
  }
  void set_sfd(uint8_t r, uint8_t sfd) override {
    configs[r].sfd_set = true;
    configs[r].sfd = sfd;
    if (configs[r].configured())
      states[r] = core::RadioState::IDLE;
    calls.push_back("set_sfd " + std::to_string(r) + " " + std::to_string(sfd));
  }
  void set_rx_min_psdu(uint8_t r, uint8_t min_psdu) override {
    configs[r].rx_min_psdu = min_psdu;
    calls.push_back("set_rx_min_psdu " + std::to_string(r) + " " + std::to_string(min_psdu));
  }
  /// Accepts every value, rounding the bandwidth up by @ref gfsk_bandwidth_rounding_hz, unless @ref refuse_gfsk.
  [[nodiscard]] bool check_gfsk(uint8_t /*r*/, const core::GfskParams &wanted,
                                core::GfskParams &applied) const override {
    if (refuse_gfsk)
      return false;
    applied = wanted;
    applied.modem.rx_bw_hz = wanted.modem.rx_bw_hz == 0 ? 0 : wanted.modem.rx_bw_hz + gfsk_bandwidth_rounding_hz;
    return true;
  }
  /// Stores @p applied as radio @p r's params.
  void set_gfsk(uint8_t r, const core::GfskParams &applied) override {
    calls.push_back("set_gfsk " + std::to_string(r));
    configs[r].gfsk = applied;
    if (configs[r].configured())
      states[r] = core::RadioState::IDLE;
  }
  int8_t set_tx_power(uint8_t r, int8_t requested) override {
    const int8_t lo = infos[r].tx_power_min_dbm, hi = infos[r].tx_power_max_dbm;
    const int8_t applied = requested < lo ? lo : (requested > hi ? hi : requested);
    configs[r].tx_power_dbm = applied;
    calls.push_back("set_tx_power " + std::to_string(r) + " " + std::to_string(requested));
    return applied;
  }
  void set_test_fcs_xor(uint8_t r, uint16_t mask) override {
    calls.push_back("set_test_fcs_xor " + std::to_string(r) + " " + std::to_string(mask));
  }
  void set_event_mask(uint8_t m) override {
    mask = m;
    calls.push_back("set_event_mask " + std::to_string(m));
  }
  void reset_protocol_state() override {
    calls.push_back("reset_protocol_state");
    mask = 0;
    for (size_t r = 0; r < configs.size(); r++) {
      configs[r] = core::RadioConfig{};
      states[r] = core::RadioState::UNCONFIGURED;
    }
  }
  void rx_on(uint8_t r, uint32_t hz, bool force) override {
    calls.push_back("rx_on " + std::to_string(r) + " " + std::to_string(hz) + (force ? " force" : ""));
    if (on_rx_on)
      on_rx_on();
  }
  void idle(uint8_t r) override { calls.push_back("idle " + std::to_string(r)); }
  void tx(uint8_t r, uint8_t seq, const codec::Tx &t) override {
    calls.push_back("tx " + std::to_string(r) + " seq " + std::to_string(seq));
    last_tx_payload.assign(t.payload, t.payload + t.payload_len);
  }
  void rx_scan(uint8_t r, const codec::RxScan &s) override {
    calls.push_back("rx_scan " + std::to_string(r) + " n " + std::to_string(s.num_freqs));
  }
  /// Records the request. The reading is not answered here: the dispatcher's tests look at what it handed over,
  /// and the radio's own tests at the reply (@ref reading_open stays set until a test clears it).
  void request_rssi(uint8_t r, uint8_t seq) override {
    calls.push_back("request_rssi " + std::to_string(r) + " seq " + std::to_string(seq));
    reading_open = true;
  }

  std::function<void()> on_rx_on;          ///< Called from rx_on(), to look at what the dispatcher did before it.
  std::vector<hal::RadioInfo> infos;       ///< Advertised facts per radio.
  std::vector<core::RadioConfig> configs;  ///< Params per radio.
  std::vector<core::RadioState> states;    ///< State per radio; a test sets it.
  uint8_t mask{0};                         ///< The event mask.
  bool refuse_gfsk{false};  ///< check_gfsk() refuses while a test sets this, as a chip that cannot do a value.
  uint32_t gfsk_bandwidth_rounding_hz{0};  ///< What check_gfsk() adds to a requested bandwidth, as a chip's step would.
  std::vector<bool> waiting;               ///< Per radio: a command waits (command_waiting()); a test sets it.
  bool reading_open{false};                ///< A request_rssi() is open (reading_pending()); a test clears it.
  std::vector<std::string> calls;          ///< Every command handed over, as text.
  std::vector<uint8_t> last_tx_payload;    ///< Payload of the last tx().
};

}  // namespace kite::test
