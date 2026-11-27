#pragma once

/// @file radio.h
/// @brief One radio's state machine (spec §9): the retune guard, the receive path, the transmit
/// path with its clear-channel check, and `event_mask` gating of what it reports.
/// @ingroup kite_core

#include "core/core_commands.h"
#include "core/event_queue.h"
#include "core/logger.h"
#include "core/reading_deadline.h"
#include "core/scan.h"
#include "core/stats.h"
#include "core/strobe.h"
#include "core/timer_queue.h"
#include "hal/platform_hal.h"
#include "hal/radio_hal.h"

#include <cstdint>

namespace kite::core {

/// @brief The behaviour of one radio, for the 802.15.4 and the `gfsk_raw` profile.
///
/// A Radio receives validated commands (see RadioCommands) and the events of its RadioHal, and
/// turns them into RadioHal calls and queued events. It does not validate: the dispatcher did.
/// Everything runs serialised, from the main loop inside a critical section or from the radio's
/// and the timers' interrupts, so it takes no locks.
///
/// **States.** Idle, Rx and Tx are the *mode*; a frame arriving is the flag `receiving_` on top of
/// Rx. The mode and the flag together give the RadioState of spec §9.
///
/// **Frame arriving.** A frame starts being received at its first sign: the SFD on 802.15.4, the
/// preamble on `gfsk_raw` when the port reports one (`on_preamble`), else its sync word. After a
/// preamble the radio waits `sync_timeout_us` for the sync word and aborts the reception with
/// `no_sync_after_preamble` when it does not come; the sync word, or the SFD, arms the end timer from
/// the deadline the port computed. The retune guard and the scan read `receiving_` only, so a
/// preamble holds them exactly as a frame does.
///
/// **Retune guard** (spec §3.1). An `rx_on` to another frequency while a frame is arriving is
/// remembered and applied when the frame ends or aborts; a newer `rx_on` replaces it, and one to the
/// current frequency cancels it; `force` applies at once and aborts the frame with `forced_retune`.
/// During a transmission the retune applies after it. On an idle radio `rx_on` starts receiving.
///
/// **Scan** (spec §3.1). `rx_scan` puts the radio into the state Scan: Rx on a frequency list, run
/// by a Scan. A frame arriving is Receiving as usual, and its end starts the hold. `rx_on`, `idle`
/// and `tx` end the scan, `rx_on` on the frequency the scan was on included. An `rx_scan` that
/// arrives while a frame is arriving starts when that frame is over.
///
/// **Commands during a transmission.** The main frame's return to receive is fixed when it is
/// handed to the RadioHal (`then_rx`), so `rx_on`, `idle` and `rx_scan` that arrive meanwhile are
/// applied when the transmission ends.
///
/// **A command that waits** (spec §2.2): the retune behind a frame, the scan behind a frame and every command
/// that arrives during a transmission. It is acked at once and takes effect later; command_waiting() says whether one
/// is waiting, and the dispatcher answers `get_rssi` with `radio_busy` meanwhile. A later `rx_on`, `rx_scan`, `idle` or
/// `tx` replaces it, which the commands above do by overwriting the same few fields (a refused command never reaches
/// the radio, so it leaves the waiting one alone).
///
/// **Signal readings** (spec §3.1 `get_rssi`). request_rssi() hands the reading to the RadioHal, which takes it once
/// the receiver listens and answers through on_rssi(); the reply is queued then. Until it is, reading_pending() is
/// true and the dispatcher takes no further command, so replies keep the order of their commands (spec §2.2). A reading
/// that is still open after core::reading::deadline_us() ends as a `radio_fault` (spec §3.1) and leaves the radio idle,
/// so a port that never answers cannot hold the host link.
/// A scan hop that falls due meanwhile waits for the reading and goes on right after it (Scan: the dwell is
/// extended once, by the time the reading needs, and the scan then goes on with the next frequency; spec §3.1), so a
/// dwell shorter than the receiver's settle still yields a reading.
///
/// **Strobes.** A `tx` with a strobe is handed to a Strobe, which sends the strobe frames and then
/// the main frame; the radio is in Tx throughout and answers with one `tx_done` for the main frame.
///
/// **Short frames** (spec §4 `rx_min_psdu`). The PHR length is known at the SFD. A frame below the
/// threshold is counted in `rx_short` there and then reported nowhere: no `rx_start`, `rx_frame`,
/// `rx_abort` (an end, an abort or a timeout of that frame is silent) and no INFO line. It is still a
/// frame in every other respect: it holds a retune, and its end starts or restarts the scan's hold.
///
/// **What the host sees.** `rx_start`, `rx_frame` with a bad FCS and `rx_abort` are queued only when enabled
/// in `event_mask`. The counters in Stats count regardless. An `idle` that arrives mid-frame drops
/// that frame without an event: none of the abort reasons describes it.
class Radio : private Scan::Listener {
 public:
  /// The collaborators a radio works with, shared by all radios.
  struct Env {
    EventQueue &queue;           ///< Where events and replies go.
    Stats &stats;                ///< Counters.
    TimerQueue &timers;          ///< For the RX end and sync timeouts.
    Logger &logger;              ///< Debug text.
    hal::PlatformHal &platform;  ///< The clock.
    const uint8_t &event_mask;   ///< The device's `event_mask`.
  };

  /// A radio numbered @p index driving @p hal.
  Radio(uint8_t index, hal::RadioHal &hal, const Env &env);

  // === Questions ===

  /// The state of spec §9.
  [[nodiscard]] RadioState state() const;
  /// The params set on this radio.
  [[nodiscard]] const RadioConfig &config() const { return config_; }
  /// What this radio advertises.
  [[nodiscard]] const hal::RadioInfo &info() const { return hal_.info(); }

  // === Params ===

  /// Sets the profile, which resets the profile's params and stops the radio.
  void set_profile(bridle::PhyProfile profile);
  /// Sets the SFD.
  void set_sfd(uint8_t sfd);
  /// Sets `rx_min_psdu`: frames announcing a shorter PHR length are dropped without an event.
  void set_rx_min_psdu(uint8_t min_psdu);
  /// Asks the port whether it can do the `gfsk_raw` params @p wanted, without changing anything.
  /// @param[out] applied what the port would apply.
  [[nodiscard]] bool check_gfsk(const GfskParams &wanted, GfskParams &applied) const;
  /// Sets the `gfsk_raw` params to @p applied, which check_gfsk() produced.
  void set_gfsk(const GfskParams &applied);
  /// Sets the development-build param `test_fcs_xor` (hal::RadioHal::set_test_fcs_xor()).
  void set_test_fcs_xor(uint16_t mask);
  /// Sets the TX power. @return the applied value in dBm.
  int8_t set_tx_power(int8_t requested_dbm);

  // === Commands (validated by the dispatcher) ===

  /// Receives on @p freq_hz (Hz, valid for the band); a frequency other than the current one is a
  /// retune, guarded as the class comment describes. On the current one, from Rx, it changes nothing.
  void rx_on(uint32_t freq_hz, bool force);
  /// Receives while cycling through @p command's list (valid, see RadioCommands::rx_scan).
  void rx_scan(const codec::RxScan &command);
  /// Stops receiving; a frame in progress is dropped without an event and a waiting retune becomes
  /// the current frequency.
  void idle();
  /// Sends @p command's frame; the radio is not transmitting and is configured. Answered by
  /// `tx_done`, or by `error(channel_busy)`, both carrying @p cmd_seq.
  void tx(uint8_t cmd_seq, const codec::Tx &command);
  /// `get_rssi`: asks the RadioHal for a fresh reading and answers command @p cmd_seq with it once it arrives. The
  /// radio is receiving, no command waits and no other reading is open.
  void request_rssi(uint8_t cmd_seq);
  /// True while a reading asked for by request_rssi() has not arrived.
  [[nodiscard]] bool reading_pending() const { return rssi_pending_; }
  /// True while a command waits for a frame or a transmission to end (see the class comment).
  [[nodiscard]] bool command_waiting() const {
    return retune_pending_ || scan_start_pending_ || after_tx_ != AfterTx::AS_REQUESTED;
  }

  // === Events from the RadioHal ===

  void on_preamble(uint32_t t_us);                                                 ///< See hal::CoreEvents.
  void on_frame_start(uint32_t t_us, uint32_t end_deadline_us, uint8_t psdu_len);  ///< See hal::CoreEvents.
  void on_frame_end(const hal::RxFrame &frame);                                    ///< See hal::CoreEvents.
  void on_frame_lost(uint32_t t_us);                                               ///< See hal::CoreEvents.
  void on_rx_abort(uint32_t t_us, uint8_t reason);                                 ///< See hal::CoreEvents.
  void on_tx_frame_done(uint32_t start_us, uint32_t end_us);                       ///< See hal::CoreEvents.
  void on_tx_busy(int8_t energy_dbm);                                              ///< See hal::CoreEvents.
  void on_rssi(int8_t dbm);                                                        ///< See hal::CoreEvents.
  void on_radio_fault(uint16_t code);                                              ///< See hal::CoreEvents.

  /// Stops everything and forgets pending work (after a reboot or a profile change).
  void reset();
  /// reset(), and the radio is unconfigured again as after a boot: every param must be set anew before
  /// `rx_on`, `rx_scan` and `tx` (spec §9). A transmission in progress ends without a `tx_done`.
  void reset_to_boot();

 private:
  /// What the radio is doing, apart from a frame arriving.
  enum class Mode : uint8_t {
    IDLE,  ///< Not listening.
    RX,    ///< Listening on freq_hz_.
    TX,    ///< Transmitting.
  };
  /// What a command that arrived during a transmission asks for once it ends.
  enum class AfterTx : uint8_t {
    AS_REQUESTED,  ///< Follow the `tx`'s `then_rx`.
    RX,            ///< `rx_on` arrived.
    IDLE,          ///< `idle` arrived.
    SCAN,          ///< `rx_scan` arrived; its list waits in @ref scan_.
  };

  /// The transmission in flight.
  struct TxContext {
    uint8_t cmd_seq{0};   ///< The `tx` it answers.
    bool then_rx{false};  ///< The main frame returns to RX by itself.
    uint32_t command_us{
        0};  ///< When the core took the `tx`, on the `t_us` clock: what the start latency is measured from.
  };

  /// The frame is over, one way or another: stops both reception timers and clears the flags.
  void clear_frame_();
  /// Reports an aborted reception (if `rx_abort` is enabled) and counts it; the frame is over.
  void abort_reception_(bridle::RxAbortReason reason, uint32_t t_us);
  /// The frame is over (ended or aborted): applies a waiting retune and re-arms the receiver if
  /// that or @p restart_rx requires it.
  void finish_reception_(bool restart_rx);
  /// Makes a waiting retune the current frequency. @return true if there was one; the caller
  /// re-tunes the chip if it is listening.
  bool take_pending_retune_();
  /// The RX end timer fired: a frame started but did not end in time.
  void on_end_timeout_();
  /// The sync timer fired: a preamble was detected and no sync word followed.
  void on_sync_timeout_();
  /// Leaves Tx for the mode the `tx` and the commands that arrived meanwhile ask for.
  /// @param sent the frame went on air (false after `channel_busy` or a fault).
  void end_transmission_(bool sent);
  /// The reading's deadline passed: the radio cannot take it, which is a fault (core::reading::FAULT_READING_OVERDUE).
  void on_reading_overdue_();
  /// The reading timer's callback on the platform alarm: calls on_reading_overdue_() of the radio in @p self.
  static void reading_timeout_thunk(void *self);
  /// The end timer's callback on the platform alarm: calls on_end_timeout_() of the radio in @p self.
  static void end_timeout_thunk(void *self);
  /// The sync timer's callback on the platform alarm: calls on_sync_timeout_() of the radio in @p self.
  static void sync_timeout_thunk(void *self);
  /// Starts the configured scan: Rx on its first frequency.
  void begin_scan_();
  /// Ends the scan and forgets one waiting to start (a frame or a transmission is in the way).
  void stop_scan_();

  // === Scan::Listener ===
  [[nodiscard]] bool frame_arriving() const override { return receiving_; }
  [[nodiscard]] bool reading_open() const override { return rssi_pending_; }
  void scan_hop(uint32_t freq_hz) override;

  uint8_t index_;          ///< The number the host knows this radio by.
  hal::RadioHal &hal_;     ///< The chip.
  Env env_;                ///< Shared collaborators.
  RadioConfig config_;     ///< Params set so far.
  Mode mode_{Mode::IDLE};  ///< Idle, listening or transmitting.
  bool receiving_{false};  ///< A frame is arriving (Rx only): a preamble or sync word was seen.
  /// The arriving frame announced fewer bytes than `rx_min_psdu`: it is followed (the retune guard, the
  /// scan hold and the end timer treat it as any frame) but produces no `rx_frame`, `rx_abort` or counter but
  /// `rx_short`. Cleared with the frame.
  bool dropped_{false};
  bool awaiting_sync_{false};                ///< Receiving, and only a preamble was seen so far (gfsk_raw).
  uint32_t freq_hz_;                         ///< The current frequency, in Hz.
  uint32_t frame_freq_hz_{0};                ///< The frequency the arriving frame started on.
  bool retune_pending_{false};               ///< An `rx_on` retune waits for the frame or the transmission to end.
  uint32_t pending_freq_hz_{0};              ///< The frequency of that retune.
  AfterTx after_tx_{AfterTx::AS_REQUESTED};  ///< See AfterTx.
  TxContext tx_;                             ///< The transmission in flight.
  TimerQueue::Timer end_timer_;              ///< Fires when an arriving frame should have ended.
  TimerQueue::Timer sync_timer_;             ///< Fires when a preamble's sync word is overdue.
  TimerQueue::Timer reading_timer_;          ///< Fires when an open reading is past core::reading::deadline_us().
  Strobe strobe_;                            ///< The strobe of the transmission in flight, if it has one.
  Scan scan_;                                ///< The scan, running or configured and waiting.
  bool scan_start_pending_{false};           ///< An `rx_scan` waits for the arriving frame to end.
  bool rssi_pending_{false};                 ///< A reading was asked of the RadioHal and has not arrived.
  uint8_t rssi_seq_{0};                      ///< The `get_rssi` the open reading answers.
};

}  // namespace kite::core
