#pragma once

/// @file sim_radio_base.h
/// @brief What every simulated radio shares: the mode, the tuning, the TX power, the channel check
/// and the timeline of a transmission from `transmit()` to `on_tx_frame_done`.
/// @ingroup kite_sim

#include "hal/core_events.h"
#include "hal/radio_hal.h"
#include "sim/sim_air.h"
#include "sim/sim_clock.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace kite::sim {

/// Attenuation from a simulated radio's TX power to the level a receiver measures, in dB. Any
/// value works; one that leaves a +8 dBm frame well above a −70 dBm threshold does.
static constexpr int SIM_PATH_LOSS_DB = 40;

/// @brief The part of a RadioHal on a SimAir that does not depend on the profile.
///
/// A derived radio supplies the model (its descriptor and timing), what it hears (the
/// SimAir::Receiver callbacks) and the frame it puts on the air (begin_tx_()). The base runs the rest
/// the same for both: after receive() the radio listens once its start-up has passed; transmit()
/// ends any reception, optionally checks the channel (a frame at or above the threshold during the
/// radio's measuring window, or at the reading's instant when it has none, means
/// `on_tx_busy` and nothing sent), puts the frame on the air at its start (at once when that has
/// passed) and afterwards reports `on_tx_frame_done`, listening again with `then_rx` after the
/// radio's turnaround, or idling.
///
/// `receive()`, `idle()` and `transmit()` abandon a frame being received.
///
/// **Signal readings.** request_rssi() reads the energy of the air on the tuned frequency once the receiver listens
/// and its RSSI has settled (Timing::rssi_settle_us after listening), and reports it with on_rssi(): at once when
/// that time has passed, else from a clock event. A `receive()` moves the reading to the new frequency, as the ports
/// do; transmit() and idle() drop it (the core asks for no reading across either).
class SimRadioBase : public hal::RadioHal, public SimAir::Receiver {
 public:
  /// The timing a model gives a radio, all in µs.
  struct Timing {
    uint32_t rx_on_latency_us;  ///< From receive() to listening.
    uint32_t rx_after_tx_us;    ///< From the end of a frame sent with `then_rx` to listening.
    uint32_t cca_settle_us;     ///< From transmit() to the start of the channel check's window, at the earliest.
    uint32_t cca_window_us;     ///< How long the check measures; it reads the peak over it. 0: one instant.
    uint32_t cca_to_start_us;   ///< From a clear reading to the first preamble bit on air, at the earliest.
    uint32_t rssi_settle_us;    ///< From the receiver listening to a reading that is trusted (a `get_rssi`).
  };

  [[nodiscard]] const hal::RadioInfo &info() const override { return info_; }
  void attach(hal::CoreEvents *events, uint8_t index) override;
  int8_t set_tx_power(int8_t requested_dbm) override;
  void idle() override;
  void receive(uint32_t freq_hz) override;
  void request_rssi() override;
  void transmit(const hal::TxRequest &request) override;

  /// Returns the radio to its state after power-up: idle, 0 dBm, nothing pending. The core that
  /// drove it is gone and attaches again. A derived radio clears its own params too.
  virtual void reset();

 protected:
  /// What the radio is doing.
  enum class Mode : uint8_t {
    IDLE,  ///< Off.
    RX,    ///< Listening (from @ref rx_ready_us_) on @ref freq_hz_.
    TX,    ///< Waiting to send, checking the channel, or sending.
  };

  /// A frame handed to transmit(), copied.
  struct PendingTx {
    hal::TxRequest request;     ///< As given; `psdu` points at @ref psdu.
    std::vector<uint8_t> psdu;  ///< The bytes of the request.
    uint64_t start_us{0};       ///< The frame's start on the SimClock.
  };

  /// A radio on @p air whose events run on @p clock, identified on the air as @p air_id (0 or more),
  /// advertising @p info and running at @p timing.
  SimRadioBase(SimClock &clock, SimAir &air, int air_id, const hal::RadioInfo &info, const Timing &timing);

  /// The model's TX power for @p requested_dbm, in dBm.
  virtual int8_t apply_tx_power_(int requested_dbm) = 0;
  /// Builds the frame of @p tx, starting at its `start_us`, and gives it to send_().
  virtual void begin_tx_(const std::shared_ptr<const PendingTx> &tx) = 0;
  /// The radio has just started listening on @ref freq_hz_ (receive(), or the end of a frame with
  /// `then_rx`): a derived radio looks for a frame already on the air. Does nothing by default.
  virtual void on_tuned_() {}
  /// The radio stopped what it did (abandon_()): a derived radio forgets its own events and locks.
  virtual void on_abandoned_() {}

  /// Puts @p frame (the one of @p tx, with its times set) on the air and schedules the end of the
  /// transmission.
  void send_(const std::shared_ptr<const PendingTx> &tx, SimAir::Frame frame);
  /// Forgets a frame being received and every pending transmission event.
  void abandon_();
  /// Schedules the reading an open request waits for, or takes it now when the receiver already listens and has
  /// settled. Does nothing without a request or while the radio is not in RX.
  void schedule_rssi_();
  /// Cancels the clock event @p id if one is pending, and clears it.
  void cancel_(SimClock::EventId &id);
  /// The level a receiver measures a frame this radio sends, in dBm.
  [[nodiscard]] int8_t tx_level_dbm_() const { return static_cast<int8_t>(tx_power_dbm_ - SIM_PATH_LOSS_DB); }

  SimClock &clock_;                   ///< Time and events.
  SimAir &air_;                       ///< The air.
  int air_id_;                        ///< Identifies frames this radio sends.
  hal::RadioInfo info_;               ///< What the model says this radio is.
  Timing timing_;                     ///< What the model says it takes.
  hal::CoreEvents *events_{nullptr};  ///< The core's sink, once attached.
  uint8_t index_{0};                  ///< The index the core knows this radio by.
  Mode mode_{Mode::IDLE};             ///< What the radio is doing.
  uint32_t freq_hz_{0};               ///< The frequency of the last receive(), in Hz.
  uint64_t rx_ready_us_{0};           ///< When the receiver is listening, on the SimClock; RX only.
  uint64_t locked_id_{0};             ///< The frame being received (SimAir::Frame::id), 0 when none.
  int8_t tx_power_dbm_{0};            ///< The applied TX power, in dBm.

 private:
  /// Schedules the start of @p tx at its start time.
  void schedule_start_(const std::shared_ptr<const PendingTx> &tx);
  /// The channel check of @p tx ran: busy, or on to the start (not sooner than the radio's turnaround).
  void check_channel_(const std::shared_ptr<PendingTx> &tx);
  /// @p tx has gone out at @p end_us: report it and leave TX.
  void finish_tx_(const PendingTx &tx, uint64_t end_us);

  SimClock::EventId cca_event_{0};    ///< The pending channel check, 0 when none.
  SimClock::EventId start_event_{0};  ///< The pending frame start, 0 when none.
  SimClock::EventId end_event_{0};    ///< The pending end of the frame on air, 0 when none.
  SimClock::EventId rssi_event_{0};   ///< The pending reading of an open request, 0 when none.
  bool rssi_wanted_{false};           ///< request_rssi() was called and the reading was not reported yet.
};

}  // namespace kite::sim
