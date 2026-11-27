#pragma once

/// @file kite_core.h
/// @brief The core: owns the radios, the event queue, the timers and the host links, and wires the
/// dispatcher's validated commands to the radios and the radios' events to the queue.
/// @ingroup kite_core

#include "core/core_commands.h"
#include "core/dispatcher.h"
#include "core/event_queue.h"
#include "core/host_link.h"
#include "core/logger.h"
#include "core/radio.h"
#include "core/rssi_probe.h"
#include "core/stats.h"
#include "core/timer_queue.h"
#include "hal/core_events.h"
#include "hal/link_hal.h"
#include "hal/platform_hal.h"
#include "hal/radio_hal.h"

#include <cstdint>
#include <optional>

namespace kite::core {

/// @brief One co-processor: everything between the host links and the RadioHal objects.
///
/// Build it in the composition root: construct, add_radio() for each radio, add_link() for each
/// host link, start(), then call poll() from the main loop. The radios' events reach it through
/// hal::CoreEvents (it attaches itself to each radio), and its timers through the platform alarm.
///
/// **Single-radio activity** (spec §1, §9): without the device capability `concurrent_radios`,
/// `rx_on`, `rx_scan` and `tx` on one radio put the others into idle first.
class KiteCore final : public RadioCommands, public hal::CoreEvents {
 public:
  /// A core that reports @p info in `ready` and uses @p platform for time and resets.
  KiteCore(const DeviceInfo &info, hal::PlatformHal &platform);

  /// Adds a radio, numbered in call order. @return its index, or `HostLinks::NO_LINK` when
  /// `MAX_RADIOS` are already added.
  uint8_t add_radio(hal::RadioHal &radio);
  /// Adds a host link. @return its index, or `HostLinks::NO_LINK` when both are added.
  uint8_t add_link(hal::LinkHal &link);

  /// Announces the boot: stages the unsolicited `ready` (message counter 0) on every link.
  void start();
  /// One main-loop pass: takes commands from the links, writes queued events to the host link. A build that
  /// measures the `get_rssi` reply (RssiProbe) also logs the reading it answered since the last pass.
  void poll();

  // === Parts, for the composition root and the tests ===
  [[nodiscard]] Stats &stats() { return stats_; }                 ///< The counters.
  [[nodiscard]] EventQueue &queue() { return queue_; }            ///< The event queue.
  [[nodiscard]] HostLinks &links() { return links_; }             ///< The host links.
  [[nodiscard]] Dispatcher &dispatcher() { return dispatcher_; }  ///< The dispatcher.
  [[nodiscard]] Logger &logger() { return logger_; }              ///< The debug log.
#ifdef KITE_DEV
  [[nodiscard]] const TimerQueue &timers() const { return timers_; }  ///< The logical timers, for the dev measurements.
#endif

  // === RadioCommands ===
  [[nodiscard]] uint8_t radio_count() const override { return radio_count_; }
  [[nodiscard]] const hal::RadioInfo &info(uint8_t radio) const override;
  [[nodiscard]] const RadioConfig &config(uint8_t radio) const override;
  [[nodiscard]] RadioState state(uint8_t radio) const override;
  [[nodiscard]] bool command_waiting(uint8_t radio) const override;
  [[nodiscard]] bool reading_pending() const override;
  [[nodiscard]] uint8_t event_mask() const override { return event_mask_; }
  void set_profile(uint8_t radio, bridle::PhyProfile profile) override;
  void set_sfd(uint8_t radio, uint8_t sfd) override;
  void set_rx_min_psdu(uint8_t radio, uint8_t min_psdu) override;
  [[nodiscard]] bool check_gfsk(uint8_t radio, const GfskParams &wanted, GfskParams &applied) const override;
  void set_gfsk(uint8_t radio, const GfskParams &applied) override;
  int8_t set_tx_power(uint8_t radio, int8_t requested_dbm) override;
  void set_test_fcs_xor(uint8_t radio, uint16_t mask) override;
  void set_event_mask(uint8_t mask) override { event_mask_ = mask; }
  void reset_protocol_state() override;
  void rx_on(uint8_t radio, uint32_t freq_hz, bool force) override;
  void idle(uint8_t radio) override;
  void tx(uint8_t radio, uint8_t cmd_seq, const codec::Tx &command) override;
  void rx_scan(uint8_t radio, const codec::RxScan &command) override;
  void request_rssi(uint8_t radio, uint8_t cmd_seq) override;

  // === hal::CoreEvents ===
  void on_preamble(uint8_t radio, uint32_t t_us) override;
  void on_frame_start(uint8_t radio, uint32_t t_us, uint32_t end_deadline_us, uint8_t psdu_len) override;
  void on_frame_end(uint8_t radio, const hal::RxFrame &frame) override;
  void on_frame_lost(uint8_t radio, uint32_t t_us) override;
  void on_rx_abort(uint8_t radio, uint32_t t_us, uint8_t reason) override;
  void on_tx_frame_done(uint8_t radio, uint32_t start_us, uint32_t end_us) override;
  void on_tx_busy(uint8_t radio, int8_t energy_dbm) override;
  void on_rssi(uint8_t radio, int8_t dbm) override;
  void on_radio_fault(uint8_t radio, uint16_t code) override;

 private:
  /// Radio number @p index, which the dispatcher has checked exists.
  [[nodiscard]] Radio &radio_(uint8_t index);
  [[nodiscard]] const Radio &radio_(uint8_t index) const;  ///< As above, for questions.
  /// Idles every radio but @p radio, unless the device offers concurrent radios.
  void idle_others_(uint8_t radio);

  DeviceInfo device_;                           ///< Identity and device capabilities.
  hal::PlatformHal &platform_;                  ///< Clock and resets.
  Stats stats_;                                 ///< Counters.
  EventQueue queue_{stats_};                    ///< Everything for the host.
  TimerQueue timers_{platform_};                ///< Logical timers.
  uint8_t event_mask_{0};                       ///< `event_mask`: all clear after every boot.
  Logger logger_{queue_, event_mask_};          ///< Debug text.
  HostLinks links_{queue_, stats_, platform_};  ///< The host links.
  Dispatcher dispatcher_;                       ///< Command validation.
  RssiProbe rssi_probe_;                        ///< The `get_rssi` reply measurement; idle unless RssiProbe::ENABLED.
  std::optional<Radio> radios_[MAX_RADIOS];     ///< The radios.
  uint8_t radio_count_{0};                      ///< Radios added.
};

}  // namespace kite::core
