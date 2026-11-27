#pragma once

/// @file radio_802154.h
/// @brief The nRF52840 RADIO as a `RadioHal` in IEEE 802.15.4 mode.
/// @ingroup kite_ports

#include "core/longest_span.h"
#include "core/profile_802154.h"
#include "hal/core_events.h"
#include "hal/platform_hal.h"
#include "hal/radio_hal.h"
#include "models/nrf52840_802154.h"

#include <cstddef>
#include <cstdint>

namespace kite::ports::nrf52840 {

/// @brief The nRF52840 radio: O-QPSK 250 kb/s, the SFD from the host, hardware-timed transmissions.
///
/// The core owns all timing; this class turns each RadioHal call into register writes and each
/// interrupt into a CoreEvents callback. What it advertises comes from the model
/// (`models::nrf52840::radio_info()`), and the timing arithmetic from the model's `plan_tx()` and
/// `plan_cca()`, which the host tests cover.
///
/// **Receiving.** `RXEN` brings the receiver up and the shortcut `READY -> START` starts it; the
/// shortcut `END -> START` restarts it after each frame, so back-to-back frames are not missed
/// while the interrupt reads the previous one. `ADDRESS` (the SFD) starts an RSSI sample and, through PPI,
/// captures the clock for `rx_frame.t_sync_us`. The PHR arrives as the first byte of the receive buffer, which is how
/// `on_frame_start` learns the frame's length when `FRAMESTART` fires.
///
/// **The next frame overwrites the receive buffer, the clock stamp and the RSSI sample** from its SFD on: 160 µs
/// after it starts (the PHR 32 µs later), the least a frame needs after the end of the one before. The interrupt
/// reads the receive events as flags, `FRAMESTART` first, and takes the steps of `models::nrf52840::rx_plan()`: the
/// `END` of the open frame before the `FRAMESTART` of the next one, never the other way round, which would ignore the
/// next frame's start and let its end reach the core with no frame open. A frame is delivered from
/// a copy of the buffer, and only when the stamp is still its own and no `FRAMESTART` followed
/// and the clock capture of the frame's `END` (PPI, `ClockChannel::RX_END`) is not older than the stamp
/// (`models::nrf52840::rx_frame_overwritten()`); otherwise the core
/// is told it was lost (`on_frame_lost`) and counts it in `rx_abort`. That takes the interrupt being held off for the
/// time from a frame's end to the next one's SFD, 808 µs between the strobe frames of the io wake-up train (352 µs
/// frames every 1000 µs), against the 100 µs of a critical section (ADR 0005). The flags of two frames merge only after
/// nearly the whole period: 1000 µs between two `END`s, and 968 µs after a `FRAMESTART` the next frame's SFD has
/// stamped the clock before the handler read the stamp. A frame whose `END` is swallowed leaves the core's reception
/// open, and its end timer counts it
/// (`no_end_after_sync`). A frame whose `FRAMESTART` the handler serves only after the next frame's SFD (968 µs on
/// that train) takes the next frame's stamp, and the capture of its own `END`, older than that stamp, gives it
/// away: it is counted lost, whichever of `PHYEND` and `END` comes first on receive, since the rule reads `END` alone.
/// The residue nothing here can see is a frame whose `FRAMESTART` the
/// handler serves only after the next frame has ended (1160 µs on that train, more than 11 times the longest hold-off
/// ADR 0005 allows): the handler then finds the next frame whole and delivers it, and the frame before it is gone
/// without a count (docs/architecture.md, "Receiving back-to-back frames on the nRF52840").
///
/// **Retuning** writes `FREQUENCY` and `PACKETPTR` first (their decision points are the next
/// RXEN/TXEN and START), then disables the radio; the shortcut `DISABLED -> RXEN` brings it back on
/// the new frequency without waiting for the disable in software.
///
/// **Transmitting.** The payload is copied behind the PHR into a transmit buffer; the hardware
/// appends the FCS (`PCNF0.CRCINC` makes the PHR count it). A timer compare fires `TXEN` through PPI at
/// `start - ramp-up`, `READY -> START` begins the frame, and `PHYEND -> DISABLE` ends it. PHYEND is the
/// last bit on the air; `END` is only the end of the memory access, about a symbol earlier. `DISABLED ->
/// RXEN` is added only for a main frame that asked for `then_rx` (a strobe frame must leave the radio
/// ready for the next `TXEN`). The PHYEND interrupt reports the frame done, with the time PPI captured
/// at that instant, and is where the core issues the next strobe slot.
///
/// **Clear-channel check.** A receiver is brought up on the transmit frequency by a timer compare,
/// an energy detect is started by a second compare once it has settled, and the `EDEND` interrupt
/// compares the level with the threshold: busy reports `on_tx_busy`, clear disables the receiver
/// and lets the transmit chain run. The detect runs `EDCNT + 1` periods of 128 µs (768 µs) and
/// `EDSAMPLE` is the peak over them, so a foreign frame anywhere in the window makes the channel busy,
/// where a single RSSI sample would miss one that ends before it. The level is converted to dBm by the
/// model's `ed_dbm()`, and the comparison with the threshold is done in software, not by the radio's
/// own CCA mode, which takes its threshold in raw counts.
///
/// **Clock.** begin() starts the HFXO and waits for it; poll() restarts it if TinyUSB stopped it.
///
/// **Signal readings.** request_rssi() stores the request; the sample is taken when the receiver has listened on its
/// frequency for model::RSSI_LISTEN_US + model::RSSI_SETTLE_US (model::rssi_step()), from inside the call when that has
/// passed already, else from poll(). No wait runs with interrupts off. A receiver that does not come up by
/// model::RSSI_READY_WAIT_US is a fault.
///
/// **Failure.** A transmission that has not ended a guard time after its planned end (a missed TXEN)
/// is reported by poll() as `radio_fault` (FAULT_TX_DID_NOT_START) and the radio goes idle.
///
/// **Errata.** The workarounds the chip needs at start-up are applied by the Adafruit core's
/// `SystemInit()`; the only one Kite's sequences touch is anomaly 78, see Nrf52840Platform::begin().
class Radio802154 final : public hal::RadioHal {
 public:
  /// The `radio_fault` code for a transmission that did not start when it should have.
  static constexpr uint16_t FAULT_TX_DID_NOT_START = 1;
  /// The `radio_fault` code for a clear-channel check whose energy detect ended while the radio was not
  /// receiving: no measurement was made, and an unmeasured channel is not a clear one.
  static constexpr uint16_t FAULT_CCA_NOT_MEASURED = 2;
  /// The `radio_fault` code for a `get_rssi` the radio could not take a reading for: the receiver was not
  /// listening within model::RSSI_READY_WAIT_US of being asked to, or the sample did not complete.
  static constexpr uint16_t FAULT_RSSI_NOT_MEASURED = 3;

  /// Bytes in the receive buffer: the PHR and the longest PSDU.
  static constexpr size_t BUFFER_SIZE = 1 + core::ieee802154::MAX_PSDU;

  /// @p clock supplies the `t_us` clock the timed actions are scheduled on. The radio touches no
  /// hardware until begin().
  explicit Radio802154(hal::PlatformHal &clock);

  /// Starts the crystal oscillator the radio needs, configures the RADIO, the PPI channels and the
  /// interrupt. Call once from `setup()`, after the platform's begin(); the radio is the object the
  /// RADIO handler reaches, so at most one exists.
  void begin();

  /// Keeps the 32 MHz crystal oscillator (HFXO) running: call it from the main loop. The radio's
  /// carrier and symbol timing need it, and TinyUSB stops it whenever USB is unplugged or suspended
  /// (it only needs it while attached), which would leave the radio on the internal oscillator.
  /// Does not wait: it starts the oscillator when it is found off. Also takes a `get_rssi` reading that has become due
  /// (see the class comment) and checks a transmission that should have ended.
  void poll();

  /// How many times poll() found the crystal oscillator stopped and started it again (TinyUSB stops it
  /// when USB suspends). Any transmission or reception in that time ran off the internal oscillator.
  [[nodiscard]] uint32_t hfxo_restarts() const { return hfxo_restarts_; }

#ifdef KITE_DEV
  /// Frames the interrupt reported lost (hal::CoreEvents::on_frame_lost()): an `END` and the next frame's `FRAMESTART`
  /// found together, or the next frame's SFD seen while the frame was read. The core counts each in `rx_abort`.
  [[nodiscard]] uint32_t rx_lost() const { return rx_lost_; }
  /// The longest the handler took to come for a receive event, in µs: for a `FRAMESTART` the time from the PHR (one
  /// byte after the SFD that stamped the clock) to the handler reading the stamp, for an `END` the time from the
  /// frame's `END` (its clock capture) to the handler reading the frame. It is the hold-off the interrupt
  /// suffered, and a lower bound when the handler found two frames' events set.
  [[nodiscard]] uint32_t rx_latency_max_us() const { return rx_latency_max_us_; }
  /// The longest run of the RADIO handler so far, from its entry to its exit, in µs, with the events it served as
  /// `what()`: a bit set of HANDLER_FRAMESTART, HANDLER_END, HANDLER_PHYEND, HANDLER_EDEND and HANDLER_DISABLED. Two
  /// reads of the `t_us` clock per run.
  [[nodiscard]] const core::LongestSpan &longest_handler() const { return longest_handler_; }
  /// The longest from the last bit of a strobe slot (its `PHYEND` capture) to the arming of the next slot, in µs: the
  /// time the handler, the core and the arming need between two frames. A slot whose gap is shorter than the radio's
  /// lead (ramp-up and the core's arming margin, 60 µs) plus the handler's time before the core reads the clock goes
  /// out late. The span's runs() count the slots armed this way.
  [[nodiscard]] const core::LongestSpan &turnaround() const { return turnaround_; }
  /// The frames of the last transmission train (a strobe, or one frame) against the `END` events the radio raised for
  /// them, counted in hardware independently of the handler, and the largest shortfall seen.
  [[nodiscard]] const models::nrf52840::TxTrainCount &train() const { return train_; }

  static constexpr uintptr_t HANDLER_FRAMESTART = 1U << 0;  ///< The run took a `FRAMESTART`.
  static constexpr uintptr_t HANDLER_END = 1U << 1;         ///< The run took an `END`.
  static constexpr uintptr_t HANDLER_PHYEND = 1U << 2;      ///< The run took a `PHYEND`.
  static constexpr uintptr_t HANDLER_EDEND = 1U << 3;     ///< The run took an `EDEND` (a clear-channel check's sample).
  static constexpr uintptr_t HANDLER_DISABLED = 1U << 4;  ///< The run took a `DISABLED`.
#endif

  [[nodiscard]] const hal::RadioInfo &info() const override { return info_; }
  void attach(hal::CoreEvents *events, uint8_t index) override;
  void set_profile(bridle::PhyProfile profile) override;
  void set_sfd(uint8_t sfd) override;
  /// Development builds: the next frame is sent with its FCS computed in software and XORed with
  /// @p mask, the hardware CRC switched off for that one frame (see transmit()).
  void set_test_fcs_xor(uint16_t mask) override { test_fcs_xor_ = mask; }
  int8_t set_tx_power(int8_t requested_dbm) override;
  void idle() override;
  void receive(uint32_t freq_hz) override;
  /// Stores the request and takes the sample inside the call when the receiver has listened and settled already, else
  /// leaves it to poll() (see the class comment): the settle is too long to wait out inside a command handler.
  void request_rssi() override;
  void transmit(const hal::TxRequest &request) override;

  /// The RADIO interrupt handler's body.
  static void on_interrupt();

 private:
  /// What the radio is doing from the core's point of view.
  enum class Mode : uint8_t {
    IDLE,  ///< Disabled, or on its way there.
    RX,    ///< Receiving, or ramping up to it.
    CCA,   ///< A clear-channel check is running; the transmission follows if the channel is clear.
    TX,    ///< A frame is scheduled or on air.
  };

  /// Handles the radio's events; see the class text.
  void handle_interrupt_();
  /// Cancels everything scheduled: the PPI chains of a transmission and a clear-channel check.
  void cancel_scheduled_();
  /// Puts the hardware CRC back after a frame that was sent with a spoiled FCS.
  void restore_crc_();
  /// Writes the shortcuts for receiving.
  static void set_receive_shorts_();
  /// Starts the receiver on @p freq_hz, from whatever state the radio is in.
  void start_receiver_(uint32_t freq_hz);
  /// Arms the transmit chain for the frame in `tx_buffer_`: TXEN at @p txen_us, with the shortcuts a
  /// frame needs once the radio is disabled (at once, or when the disable that is started ends).
  void arm_transmit_(uint32_t txen_us);
  /// Called when the radio has reached the disabled state while a transmission waits for it.
  void on_disabled_for_transmit_();
  /// A frame started (`FRAMESTART`): takes its stamp and reports it to the core.
  void on_receive_start_();
  /// A frame ended (`END`): reports it to the core, or reports it lost when the next frame overwrote it.
  void on_receive_end_();
  /// A frame cannot be handed over: tells the core, which counts it. @p sync_us is the frame's SFD stamp
  /// (models::nrf52840::lost_frame_t_us()).
  void on_receive_lost_(uint32_t sync_us);
  /// Development builds: keeps the longest time the handler took to come for a receive event due at @p due_us
  /// (rx_latency_max_us()); nothing otherwise.
  void note_rx_latency_(uint32_t due_us);
  /// Takes one step of models::nrf52840::rx_plan().
  void take_rx_step_(models::nrf52840::RxStep step);
  /// A frame was sent: reports it to the core and sets up what follows.
  void on_transmit_end_();
  /// The clear-channel check's energy detect is done.
  void on_cca_sample_();

  hal::PlatformHal &clock_;                    ///< The `t_us` clock.
  models::nrf52840::EndCaptureGate end_gate_;  ///< Owns the register of the END capture and the check's compare.
  hal::RadioInfo info_;                        ///< What the radio advertises, from the model.
  hal::CoreEvents *events_{nullptr};           ///< The core's event sink, set by attach().
  uint8_t index_{0};                           ///< The radio's index in the core, set by attach().
  uint32_t freq_hz_{0};                        ///< The frequency the radio is set to, in Hz.
  volatile Mode mode_{Mode::IDLE};             ///< What the radio is doing; the interrupt and poll() both read it.
  bool awaiting_disabled_{false};     ///< A transmission waits for the DISABLED event before its shortcuts are set.
  bool frame_active_{false};          ///< Between `on_frame_start` and the frame's end.
  uint32_t stamp_us_{0};              ///< The clock stamp of the frame open, taken at its start (`rx_frame.t_sync_us`).
  uint8_t rx_buffer_[BUFFER_SIZE]{};  ///< Receive buffer: PHR, then the PSDU with its FCS.
  uint8_t tx_buffer_[BUFFER_SIZE]{};  ///< Transmit buffer: PHR, then the payload (the FCS is appended by the radio).
  uint16_t test_fcs_xor_{0};          ///< The mask for the next frame's FCS (set_test_fcs_xor()); 0 = none.
  bool crc_overridden_{false};        ///< The hardware CRC is off for the frame in flight, which carries its own FCS.
  uint32_t hfxo_restarts_{0};         ///< How often poll() had to start the crystal oscillator again.
#ifdef KITE_DEV
  uint32_t rx_lost_{0};                   ///< Frames reported lost, see rx_lost().
  uint32_t rx_latency_max_us_{0};         ///< The longest receive-event latency so far, see rx_latency_max_us().
  core::LongestSpan longest_handler_;     ///< The longest handler run so far, see longest_handler().
  core::LongestSpan turnaround_;          ///< Slot end to the next slot armed, see turnaround().
  models::nrf52840::TxTrainCount train_;  ///< Frames armed against hardware `END` counts, see train().
  bool in_frame_done_{false};             ///< on_transmit_end_() is inside the core's on_tx_frame_done() call.
#endif
  uint32_t tx_start_us_{0};      ///< When the frame in flight goes on air, on the `t_us` clock; reported in `tx_done`.
  uint32_t tx_txen_us_{0};       ///< When its TXEN is due, on the `t_us` clock.
  uint32_t tx_deadline_us_{0};   ///< When the frame must have ended, or the radio has failed, on the `t_us` clock.
  bool tx_then_rx_{false};       ///< The frame in flight returns to receiving on its frequency.
  int8_t cca_threshold_dbm_{0};  ///< The check's threshold: a level at or above it is busy.
  volatile bool rssi_requested_{false};  ///< A `get_rssi` waits for its sample (request_rssi(), taken by poll() when
                                         ///< due); idle(), also from the core's timer interrupt, clears it.
  /// When the receiver was last asked to listen on freq_hz_ (a retune, or the end of a frame sent with `then_rx`), on
  /// the `t_us` clock; model::rssi_step() counts from it. Written by the interrupt at the end of a frame. A frame
  /// received with the END -> START shortcut does not move it: the receiver never stopped listening.
  volatile uint32_t listen_asked_us_{0};

  /// Takes the pending reading when model::rssi_step() says so, or reports the fault; the caller holds the critical
  /// section. Answers through CoreEvents.
  void take_rssi_if_due_();
};

}  // namespace kite::ports::nrf52840
