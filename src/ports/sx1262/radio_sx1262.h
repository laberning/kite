#pragma once

/// @file radio_sx1262.h
/// @brief The SX1262 in GFSK packet mode as a RadioHal: the chip's command sequences over a SpiBus, run
/// from the main loop, with the events entering the core inside critical sections.
/// @ingroup kite_ports

#include "hal/core_events.h"
#include "hal/platform_hal.h"
#include "hal/radio_hal.h"
#include "hal/spi_bus.h"
#include "models/sx1262_gfsk.h"

#include <cstddef>
#include <cstdint>

namespace kite::ports::sx1262 {

/// What a board tells the port about the module around the chip.
struct Board {
  /// The `SetDio3AsTcxoCtrl` voltage code of the module's TCXO (datasheet: 0x00 1.6 V, 0x01 1.7 V,
  /// 0x02 1.8 V ...). The Wio-SX1262 has a 1.8 V TCXO.
  uint8_t tcxo_voltage_code{0x02};
};

/// Fault codes of CoreEvents::on_radio_fault() for this chip.
namespace fault {
static constexpr uint16_t BUSY_TIMEOUT = 1;  ///< A bus transfer failed: BUSY did not fall (the chip does not answer) or
                                             ///< the bus did not finish a frame in time.
static constexpr uint16_t DEVICE_ERRORS = 2;  ///< `GetDeviceErrors` was not 0 after the start-up (TCXO, calibration).
static constexpr uint16_t BAD_PARAMS = 3;     ///< The chip has no register for params the core accepted.
static constexpr uint16_t TX_TIMEOUT =
    4;  ///< No `TxDone` by the frame's deadline and the chip's IRQ word does not show it either.
static constexpr uint16_t DIO1_SILENT =
    5;  ///< The chip raised `TxDone` but DIO1 gave no edge: the line is not connected.
}  // namespace fault

/// @brief The SX1262 behind a SpiBus.
///
/// **Intent, not calls.** The core calls receive(), idle() and transmit() from timer callbacks and
/// critical sections, where a transfer (a `SetRfFrequency` and its BUSY wait alone exceed the 100 µs
/// budget of ADR 0005) must not run. They store what the core wants; poll() carries it out. A newer
/// receive() or idle() replaces an older one that has not run (a scan hop every 2.7 ms costs one
/// store); a transmit() is never replaced.
///
/// **Events.** The DIO1 line is routed from `TxDone`, `RxDone`, `PreambleDetected` and `SyncWordValid`.
/// The bus captures each rising edge in hardware, so the time of an event is exact although poll()
/// reads the IRQ word later. DIO1 stays high until the word is cleared, so an event that sets another
/// bit before the port reads it brings no new edge: the later time is then derived (a sync word from the
/// preamble edge plus its own airtime, the end of a capture from the sync word and `rx_capture_bytes`).
/// Each callback into the core is wrapped in a CriticalSection, because poll() runs outside one.
///
/// **A preamble with no sync word** is not the port's business: the core's sync timer aborts the
/// reception and calls receive() again, which stands the chip down and starts it afresh, clearing the
/// IRQ word. A frame read leaves the chip in receive (the port re-arms before it reports the frame).
///
/// **Transmission start.** The chip has no edge for the first preamble bit. The port timestamps the end of the
/// `SetTx` transfer and reports the frame's start as that time plus `RAMP_UP_US` of the model, and its end as the
/// hardware-captured `TxDone` edge, so the reported duration is the chip's own.
///
/// **Clear-channel check.** The core asks for it with TxRequest::cca: the chip listens on the frequency
/// for the model's start-up and RSSI settle, and a reading at or above the threshold is reported with
/// on_tx_busy() and leaves the chip receiving on that frequency with `then_rx`, in standby otherwise.
///
/// **Signal readings.** request_rssi() stores the wish like the other intents; poll() reads `GetRssiInst` once the
/// receiver has listened for the model's start-up and RSSI settle (`RX_ON_LATENCY_US` plus `RSSI_SETTLE_US` after
/// `SetRx`, and not before the post-transmission settle after a `then_rx`), and reports it with
/// CoreEvents::on_rssi(). Nothing is cached: the reading is taken after the request, on the frequency the chip is
/// tuned to, also right after a retune or a transmission and on a channel listened on for a long time. A request
/// that arrives while a frame is being received is answered during the frame.
///
/// **Faults.** A BUSY timeout, or device errors after the start-up, is reported with on_radio_fault(); the
/// radio is then idle and ignores intents until the device restarts, and answers a signal reading asked of it with
/// the same fault. (A restart from set_profile() would block inside the core's critical section.)
class RadioSx1262 final : public hal::RadioHal {
 public:
  /// A port on @p bus for the module described by @p board; @p platform provides the clock and the
  /// critical sections.
  RadioSx1262(hal::SpiBus &bus, hal::PlatformHal &platform, const Board &board);

  /// Resets and configures the chip (datasheet start-up: TCXO, calibration, DC-DC, RF switch, PA, IRQs).
  /// Blocks for the chip's start-up; call once at boot before the core runs.
  /// @return false on a fault (also reported through the events once they are attached).
  bool init();

  /// The port's work: reads the IRQ word of every captured DIO1 edge, carries out the stored intent,
  /// runs the clear-channel check, and keeps the cached RSSI fresh while receiving. Call every pass of
  /// the main loop.
  void poll();

  // === hal::RadioHal ===
  [[nodiscard]] const hal::RadioInfo &info() const override { return info_; }
  void attach(hal::CoreEvents *events, uint8_t index) override;
  void set_profile(bridle::PhyProfile profile) override;
  void set_sfd(uint8_t /*sfd*/) override {}  // an 802.15.4 param: the core never sends it to this radio
  [[nodiscard]] bool check_gfsk(const hal::GfskConfig &wanted, hal::GfskConfig &applied) const override;
  void set_gfsk(const hal::GfskConfig &applied) override;
  int8_t set_tx_power(int8_t requested_dbm) override;
  void idle() override;
  void receive(uint32_t freq_hz) override;
  /// Stores the request; poll() answers it (see the class comment).
  void request_rssi() override;
  /// True while a frame is open and its end edge is captured but not yet read: the core's end timer then waits
  /// instead of aborting a frame that ended in time.
  [[nodiscard]] bool rx_end_pending() override { return in_frame_ && bus_.dio1_edge_pending(); }
  void transmit(const hal::TxRequest &request) override;

 private:
  /// What the chip is doing.
  enum class Mode : uint8_t {
    STANDBY,  ///< Standby with the crystal running, RF switch off.
    RX,       ///< Receiving continuously.
    CCA,      ///< Listening for the clear-channel check, until the reading is due.
    TX,       ///< Transmitting.
  };

  /// The stored wish of the core for the radio when it is not transmitting.
  enum class Intent : uint8_t {
    NONE,  ///< Nothing new.
    IDLE,  ///< Standby.
    RX,    ///< Receive on @ref intent_freq_hz_.
  };

  /// A frame handed to transmit(), copied.
  struct PendingTx {
    hal::TxRequest request;                              ///< As given; `psdu` points at @ref bytes.
    uint8_t bytes[models::sx1262::MAX_PAYLOAD_BYTES]{};  ///< The payload.
  };

  /// Sends the command @p cmd of @p len bytes (opcode first); a reply of the same length goes to @p reply
  /// when it is not null. Latches a fault and returns false when the chip does not answer.
  bool command_(const uint8_t *cmd, size_t len, uint8_t *reply = nullptr);
  /// A transmission passed its deadline: reads the IRQ word to say whether the chip never finished
  /// (TX_TIMEOUT) or finished with no edge on DIO1 (DIO1_SILENT), and reports the fault.
  void tx_overdue_();
  /// Reports the fault @p code once and stops the radio.
  void fault_(uint16_t code);
  /// Calls @p fn on the core's events inside a critical section; does nothing when no core is attached.
  template<class Fn> void to_core_(Fn fn);

  // === Chip sequences ===
  /// Standby, then the params the modem and the packet need if they changed.
  bool standby_();
  /// Programs what the chip does not have of the current config: the modulation and the sync word when the
  /// modem changed, the receiver's packet params also after a transmission left its own there.
  bool apply_modem_();
  /// `SetRfFrequency` to @p freq_hz.
  bool tune_(uint32_t freq_hz);
  /// Standby, tune, clear the IRQ word, RF switch on, `SetRx` without timeout.
  bool enter_rx_(uint32_t freq_hz);
  /// The sequence of a transmission from standby: packet params, buffer, erratum, `SetTx`.
  bool start_tx_();
  /// Starts the clear-channel check of the pending transmission.
  bool start_cca_();
  /// The reading of the check is due: busy, or on to the transmission.
  void finish_cca_();
  /// The RSSI of the chip right now in dBm (`GetRssiInst`).
  bool read_rssi_now_(int8_t &dbm);
  /// The open request's reading is due: reads it and reports it to the core.
  void answer_rssi_();
  /// Reads and clears the IRQ word. @return false on a fault.
  bool read_irq_(uint16_t &irq);
  /// Handles one DIO1 edge captured at @p t_us.
  void handle_edge_(uint32_t t_us);
  /// The `rx_capture_bytes` bytes after a sync word are in the chip's buffer: reads them and reports the frame.
  /// @param end_us the DIO1 edge that signalled the end, when @p has_end (the frame event carries it).
  void read_frame_(uint32_t sync_us, uint32_t end_us, bool has_end);
  /// The transmission ended at @p end_us: reports it, and starts receiving again with `then_rx`.
  void finish_tx_(uint32_t end_us);

  hal::SpiBus &bus_;                  ///< The chip's wires.
  hal::PlatformHal &platform_;        ///< The clock and the critical sections.
  Board board_;                       ///< The module.
  hal::RadioInfo info_;               ///< What the model advertises.
  hal::CoreEvents *events_{nullptr};  ///< The core, once attached.
  uint8_t index_{0};                  ///< The index the core knows the radio by.
  bool faulted_{false};               ///< A fault was reported and the radio ignores intents.
  uint16_t fault_code_{0};            ///< The code of that fault; a reading asked for afterwards is answered with it.
  hal::GfskConfig config_;            ///< The applied modem params; zero fields are not set yet.
  bool modem_dirty_{true};            ///< The chip does not have @ref config_ yet.
  bool packet_dirty_{true};           ///< The chip's packet params are not the receiver's (a frame's, or none yet).
  int8_t power_dbm_{0};               ///< The applied TX power.
  bool power_dirty_{true};            ///< The chip does not have @ref power_dbm_ yet.
  Mode mode_{Mode::STANDBY};          ///< What the chip is doing.
  Intent intent_{Intent::NONE};       ///< What the core wants next.
  uint32_t intent_freq_hz_{0};        ///< The frequency of an RX intent, in Hz.
  uint32_t freq_hz_{0};               ///< The frequency the chip is tuned to, in Hz; 0 when unknown.
  bool tx_pending_{false};            ///< A transmit() waits in @ref tx_ for its turn.
  PendingTx tx_;                      ///< The pending or running transmission.
  uint32_t settle_until_us_{0};       ///< No new intent is taken before this time (after a transmission).
  bool settling_{false};              ///< @ref settle_until_us_ applies.
  uint32_t cca_due_us_{0};            ///< When the reading of the clear-channel check is due.
  uint32_t tx_deadline_us_{0};        ///< When a transmission in flight is overdue, on the `t_us` clock.
  uint32_t tx_settx_done_us_{
      0};  ///< When the `SetTx` transfer completed, on the `t_us` clock: the frame's start is derived from it.
  uint32_t sync_us_{0};         ///< When the sync word of the frame being received ended.
  uint32_t preamble_us_{0};     ///< When the preamble of the frame being received was detected.
  bool in_frame_{false};        ///< A sync word was reported and the capture has not completed.
  bool rssi_requested_{false};  ///< request_rssi() was called and not answered yet.
  uint32_t rssi_due_us_{0};     ///< Not before this time on the `t_us` clock is the receiver's reading trusted.
};

}  // namespace kite::ports::sx1262
