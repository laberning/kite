#pragma once

/// @file nrf52840_802154.h
/// @brief The nRF52840 RADIO in 802.15.4 mode as data and pure functions: what `ready` advertises,
/// the TX power steps, the frequency register and the reset-cause mapping. The port programs the
/// registers with these values and the simulator reports the same, so both describe one radio.
///
/// Sources are the nRF52840 Product Specification, chapters "RADIO — 2.4 GHz radio" (modes,
/// ramp-up timing, registers TXPOWER and FREQUENCY) and "POWER" (register RESETREAS).
/// @ingroup kite_models

#include "bridle_enums.h"
#include "core/reading_deadline.h"
#include "core/time.h"
#include "hal/radio_hal.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace kite::models::nrf52840 {

// === What the radio advertises (spec §4 `radio` info) ===

/// Ramp-up from TXEN/RXEN to on air/listening with `MODECNF0.RU = Fast`, in µs (product
/// specification, RADIO "Radio timing": 40 µs against 130 µs for the default ramp-up). Fast
/// ramp-up is what lets a 3-byte strobe frame repeat every 977 µs and the reply window of 300 µs
/// after a main frame be met.
static constexpr uint16_t RAMP_UP_US = 40;

/// Worst-case error of a timed frame start, in µs (`strobe_jitter_us` in `ready`). A start is a
/// hardware chain, timer compare -> PPI -> TXEN -> fast ramp-up, so software latency does not
/// enter. What remains is the 1 µs granularity of the 1 MHz timer, under 1 µs of PPI and ramp-up
/// variation, and margin for both; the bench check C5 confirms it.
///
/// It describes a slot that goes out at its planned start. The core arms a slot from the handler of the one before it
/// and plans it no earlier than its clock reading plus `RAMP_UP_US` and `hal::TX_ARM_MARGIN_US`; the reading comes 2 to
/// 5 µs after that slot's `PHYEND`, and the compare and PPI chain are armed 8 to 14 µs after the reading, inside the
/// margin. A slot is therefore on time only when its gap to the slot before it (period minus airtime) is at least
/// 62 to 65 µs. Below that it starts late by the missing gap, the lateness adds up, and a slot more than half a period
/// behind is skipped and counted in `strobe_late` (at a gap of 40 µs, one slot in 27 to 31); the jitter above holds
/// only from that gap on.
/// \todo The bench measured up to 40 µs from a slot's end to the next slot armed and 6 to 7 skipped of 433 slots at a
/// gap of 60 µs. That count means the slots fell about 11 µs behind each, not 2 to 5 µs (which would skip 1 to 3), so
/// the least gap on the bench is nearer 71 µs; the reading delay and the 8 to 14 µs of arming have no direct
/// measurement.
static constexpr uint16_t STROBE_JITTER_US = 5;

/// The radio's descriptor: one 802.15.4 radio, channel centres 2405..2480 MHz (spec §1),
/// `max_payload` 125 (a 127-byte PSDU minus the FCS the radio appends), TX power -40..+8 dBm.
/// Capabilities: `strobe`, `scheduled_tx`, `rx_scan` and `cca`; the retired capability bits are 0 (spec §4).
/// The preamble is the profile's fixed one, so `max_preamble_bytes` is 0.
hal::RadioInfo radio_info();

/// The device capabilities of a Kite build for this chip: `bootloader` and `usb_cdc` (spec §3.2).
/// Kite has one radio at a time, so never `concurrent_radios`.
static constexpr uint32_t DEVICE_CAPS = bridle::device_caps::BOOTLOADER | bridle::device_caps::USB_CDC;

/// The chip's registered id in `ready` (spec §3.2).
static constexpr bridle::ChipId CHIP_ID = bridle::ChipId::NRF52840;

// === Timed transmission ===

/// The least time, in µs, between reading the clock and a timer compare that starts the radio, so
/// the compare is armed before the counter reaches it (a compare fires only on equality). Four
/// timer counts of margin cover the register writes between the read and the arming.
static constexpr uint32_t MIN_ARM_US = 5;

/// How long the radio needs to get from receiving or transmitting to disabled, in µs, before a RXEN
/// or TXEN is accepted: the tasks are ignored in any other state. A few µs by the product
/// specification; this is a margin. A clear-channel check that starts the receiver in place of a
/// running one must leave it.
static constexpr uint32_t RADIO_DISABLE_US = 20;

/// From a receiver being asked to listen on a frequency (a retune, or the end of a frame sent with `then_rx`) to it
/// listening, in µs: the disable of what the radio was doing (RADIO_DISABLE_US), then the ramp-up (RAMP_UP_US).
static constexpr uint32_t RSSI_LISTEN_US = RADIO_DISABLE_US + RAMP_UP_US;

/// The longest a `get_rssi` waits for the receiver to listen on the commanded frequency, in µs: RSSI_LISTEN_US with
/// MIN_ARM_US to spare. A receiver that is not listening by then has no reading to give and the port reports a fault
/// instead of returning the register's old value.
static constexpr uint32_t RSSI_READY_WAIT_US = RSSI_LISTEN_US + MIN_ARM_US;

#ifndef KITE_NRF_RSSI_SETTLE_US
/// The settle a build uses unless the make variable `KITE_NRF_RSSI_SETTLE_US` names another, for a re-measurement
/// (docs/testing.md); the figure is RSSI_SETTLE_US's.
#define KITE_NRF_RSSI_SETTLE_US 15
#endif

/// How long the receiver must have listened on a frequency, beyond RSSI_LISTEN_US, before the RSSI sample shows the
/// level of that frequency, in µs. Measured on the bench with the method of docs/testing.md: a build that samples
/// exactly at the settle (KITE_NRF_RSSI_SPIN), a reference board sending a carrier on the new frequency before the
/// command, and per round one reading in the same write as the retuning `rx_on` against one in its own write
/// 0.27 to 21 ms later, pairs more than 10 dB apart (a reading in a gap of the carrier) set apart. With the 60 µs of
/// RSSI_LISTEN_US, 10 µs more is the smallest swept value (0, 10, 20 µs, ...) whose readings match the settled level
/// on average: at 0 µs 12 of 80 pairs read 2 to 10 dB low (mean -0.86 dB), at 10 µs 2 of 80 (mean -0.09 dB), at 15 µs
/// none (mean +0.26 dB). The constant is 10 µs plus 50 %, 15 µs. A sample taken as soon as the radio entered Rx,
/// before RSSI_LISTEN_US, read 8 to 10 dB low. The product specification's figure is the separate
/// RSSI_SETTLE_DATASHEET_US, which happens to be equal.
static constexpr uint32_t RSSI_SETTLE_US = KITE_NRF_RSSI_SETTLE_US;

/// True while the default of RSSI_SETTLE_US is an unmeasured placeholder. The release check refuses an image while
/// core::reading::BOUNDS_ARE_PLACEHOLDERS is true, and the assertion below keeps that flag from being cleared while
/// this one is set, so a release cannot ship an unmeasured settle. RSSI_SETTLE_US is measured, so it is false.
static constexpr bool RSSI_SETTLE_IS_PLACEHOLDER = false;
static_assert(!RSSI_SETTLE_IS_PLACEHOLDER || core::reading::BOUNDS_ARE_PLACEHOLDERS,
              "measure the RSSI settle, docs/testing.md, before the reading bounds are final");

#ifdef KITE_NRF_RSSI_SPIN
#ifndef KITE_RSSI_PROBE
#error "KITE_NRF_RSSI_SPIN is for a measuring build: build it with KITE_RSSI_PROBE=1 and never release it"
#endif
#endif

/// Whether this build makes `request_rssi()` spin until the sample is taken (`make build KITE_NRF_RSSI_SPIN=1`, only
/// with KITE_RSSI_PROBE). A request that is not due when the command arrives is otherwise sampled on the next
/// `poll()` pass, about 190 µs later, so a sweep of RSSI_SETTLE_US cannot resolve a value below one pass. The spin
/// samples at the settle exactly, at the price of a critical section as long as RSSI_LISTEN_US + RSSI_SETTLE_US after a
/// retune, RSSI_SPIN_CAP_US at most (ADR 0005's budget is 100 µs). For measurement only; a release build never contains
/// it.
#ifdef KITE_NRF_RSSI_SPIN
static constexpr bool RSSI_SPIN = true;
#else
static constexpr bool RSSI_SPIN = false;
#endif

/// The longest the measuring spin (RSSI_SPIN) waits for the request to be taken, in µs. A request taken sooner ends
/// it; one that is not due or faulted by then is left to poll().
static constexpr uint32_t RSSI_SPIN_CAP_US = 3000;

/// The RSSI settling time after a signal level change, in µs, as the nRF52840 Product Specification states it
/// (v1.5, 6.20.15.9 "Received signal strength indicator (RSSI) specifications", `RSSISETTLE` 15 µs; the text of 6.20.8
/// says the RSSI settles "approximately" then). The datasheet's figure, kept apart from the measured RSSI_SETTLE_US;
/// the sample period `RSSIPERIOD` of the same table is 0.25 µs, far inside MIN_ARM_US.
static constexpr uint32_t RSSI_SETTLE_DATASHEET_US = 15;

/// The longest a `get_rssi` reading takes on this radio, in µs: the wait for the receiver (RSSI_READY_WAIT_US), its
/// settle (RSSI_SETTLE_US), then the sample, which the port allows MIN_ARM_US (hal::RadioInfo::rssi_ready_us). A
/// reading on a channel listened on for longer takes none of the first two.
static constexpr uint32_t RSSI_READING_MAX_US = RSSI_READY_WAIT_US + RSSI_SETTLE_US + MIN_ARM_US;

/// What the port does next for a `get_rssi` that is waiting for the receiver (rssi_step()).
enum class RssiStep : uint8_t {
  WAIT,    ///< Not yet: look again on the next pass.
  SAMPLE,  ///< The receiver listens and its RSSI has settled: take the sample now.
  FAULT,   ///< The receiver did not come up in RSSI_READY_WAIT_US: no reading can be given.
};

/// The next step of a reading, from @p asked_us (when the receiver was asked to listen on its frequency, on the
/// `t_us` clock), @p now_us and whether the radio is in a receiving state. The settle counts from the ask, so a
/// reading on a channel listened on for longer is due at once, and one right after a retune or a transmission waits
/// out the rest of RSSI_LISTEN_US + RSSI_SETTLE_US. Spans are elapsed times, right across the wrap of the clock.
/// A stamp older than the wrap (about 71.6 minutes) looks recent and costs one settle, never a premature sample.
constexpr RssiStep rssi_step(uint32_t asked_us, uint32_t now_us, bool listening) {
  const uint32_t elapsed_us = core::elapsed_us(asked_us, now_us);
  if (!listening)
    return elapsed_us >= RSSI_READY_WAIT_US ? RssiStep::FAULT : RssiStep::WAIT;
  return elapsed_us >= RSSI_LISTEN_US + RSSI_SETTLE_US ? RssiStep::SAMPLE : RssiStep::WAIT;
}

/// Waits until @p done() holds or @p limit_us have passed on the clock @p now_us(), polling both: the wait of a
/// `get_rssi` for its sample. The span is measured as an elapsed time, so it is right across the wrap of the `t_us`
/// clock; it is a template so that the host tests can run it on a fake register and clock.
/// @return whether @p done() holds at the end.
template<class Done, class Now> bool wait_for(Done done, uint32_t limit_us, Now now_us) {
  const uint32_t started_us = now_us();
  while (!done() && core::elapsed_us(started_us, now_us()) < limit_us) {
  }
  return done();
}

/// How long the receiver must have been listening before the end of a frame's SFD to synchronise on
/// the frame, in µs. The preamble (4 octets, 128 µs) and the SFD (32 µs) take 160 µs on the air; a
/// receiver that tunes in part-way through the preamble may still lock. Hardware observation, nRF52840
/// in 802.15.4 mode: short strobes that a scan with a 1000 µs dwell crosses are missed entirely in 2.6
/// to 3.3 percent of trains (the measured rates), which a lead of 128 to 160 µs predicts (2.6 to
/// 4.7 percent) and a lead of 32 µs (the SFD alone) does not. A frame whose SFD ends sooner than this
/// after the receiver started listening is missed.
static constexpr uint32_t RX_SYNC_LEAD_US = 128;

/// How long the receiver needs after RXEN before the energy detect starts, in µs: the receive chain has
/// to settle on the new frequency before the first 128 µs period is a measurement of that channel.
/// Product specification, RADIO "Energy detection" and the RX ramp-up timing; the bench check C15
/// confirms a clear-channel check at a known level.
static constexpr uint32_t ED_SETTLE_US = 30;

/// One period of the energy detect, in µs: 8 symbols of 16 µs (product specification, RADIO "Energy
/// detection").
static constexpr uint32_t ED_PERIOD_US = 128;

/// The gap between two frames of the foreign train the window is sized for (352 µs frames every 1000 µs),
/// in µs.
static constexpr uint32_t FOREIGN_TRAIN_GAP_US = 1000 - 352;

/// The value for register `EDCNT` of a clear-channel check. The radio runs `EDCNT + 1` periods
/// back to back and `EDSAMPLE` holds the peak over them (product specification, RADIO "Energy
/// detection": a loop count of N periods is `EDCNT` = N - 1). 5 is six periods.
static constexpr uint32_t ED_COUNT_REGISTER = 5;

/// How long the energy detect of a clear-channel check measures, in µs: `EDCNT + 1` periods, 768 µs.
/// It is longer than the 648 µs gap between two frames of a foreign train of 352 µs frames every
/// 1000 µs, so a window that starts at any phase of such a train overlaps a frame; five periods
/// (640 µs) would not.
static constexpr uint32_t ED_WINDOW_US = (ED_COUNT_REGISTER + 1) * ED_PERIOD_US;

/// From the end of the energy detect to the TXEN of the transmission it clears, in µs: the `EDEND`
/// interrupt that reads the sample, and the RX -> disabled transition the radio needs before TXEN is
/// accepted. Generous on purpose: if it is too short the transmission starts late (see plan_cca()), if
/// it is too long only the clear-channel check starts earlier.
static constexpr uint32_t CCA_DECISION_US = 40;

/// The moments of one timed transmission, on the `t_us` clock.
struct TxPlan {
  uint32_t txen_us{0};   ///< When the TXEN task fires (timer compare through PPI).
  uint32_t start_us{0};  ///< When the first preamble bit goes on air: `txen_us + RAMP_UP_US`.
};

/// Plans a transmission that starts at @p start_us, read at @p now_us. The start is kept when the
/// ramp-up fits before it with the margin MIN_ARM_US to spare; otherwise TXEN is as early as
/// possible and the start follows it, later than asked (the core reports the actual start).
TxPlan plan_tx(uint32_t start_us, uint32_t now_us);

/// The moments of a transmission preceded by a clear-channel check, on the `t_us` clock. The check
/// is an energy detect in receive mode on the transmit frequency, then the transmission as in TxPlan.
struct CcaPlan {
  uint32_t rxen_us{0};   ///< When RXEN fires: the receiver starts on the transmit frequency.
  uint32_t ed_us{0};     ///< When the energy detect starts: `ED_SETTLE_US` after the receiver is ready.
  uint32_t txen_us{0};   ///< When TXEN fires, if the channel is clear: the detect's end plus `CCA_DECISION_US`.
  uint32_t start_us{0};  ///< When the first preamble bit goes on air, if the channel is clear.
};

/// The time a clear-channel check needs ahead of the start, in µs: receiver ramp-up, settling, the
/// energy detect window, the decision, and the transmitter ramp-up: 40 + 30 + 768 + 40 + 40 = 918.
static constexpr uint32_t CCA_LEAD_US = RAMP_UP_US + ED_SETTLE_US + ED_WINDOW_US + CCA_DECISION_US + RAMP_UP_US;

// The model keeps the bounds the spec states for the 802.15.4 profile (spec §4 profile table).
static_assert(RAMP_UP_US <= bridle::profile_ieee802154_oqpsk_250k::RX_START_US, "rx_on listens later than the bound");
static_assert(RAMP_UP_US <= bridle::profile_ieee802154_oqpsk_250k::TX_START_US, "tx starts later than the bound");
static_assert(CCA_LEAD_US <= bridle::profile_ieee802154_oqpsk_250k::TX_START_CCA_US,
              "tx with cca starts later than the bound");
static_assert(ED_WINDOW_US > FOREIGN_TRAIN_GAP_US,
              "the energy detect must outlast the gap of a 1 ms train of 352 us frames");

/// Plans a clear-channel check and the transmission after it, for a start at @p start_us read at
/// @p now_us. The check begins CCA_LEAD_US before the start; when that is already too close, it
/// begins as early as possible, which leaves the radio RADIO_DISABLE_US to switch off whatever it
/// is doing, and the start moves later by the difference (spec §5: the start latency of 1 ms
/// includes the check).
CcaPlan plan_cca(uint32_t start_us, uint32_t now_us);

// === Received frames in RAM ===

// What the radio leaves in RAM after the PHR (hardware observation, nRF52840 in 802.15.4 mode): the
// PSDU without its FCS, then one byte of link quality (the radio's energy-detect based LQI), and not
// the two FCS bytes the PHR counts. The FCS is checked by the hardware (`CRCSTATUS`) and discarded.

/// The factor from the radio's LQI byte to the IEEE 802.15.4 range (0..255), per Nordic's 802.15.4 driver.
static constexpr unsigned LQI_SCALE = 4;
/// The shortest PHR (FCS counted) for which the radio's LQI is valid: three octets.
static constexpr uint8_t LQI_MIN_PHR = 3;

/// The IEEE 802.15.4 link quality for the LQI byte the radio stores after a received frame: the byte
/// times LQI_SCALE, saturating at 255, and 0 for a frame whose PHR is below LQI_MIN_PHR. @p phr is the PHR.
constexpr uint8_t lqi_from_register(uint8_t stored, uint8_t phr) {
  const unsigned scaled = stored * LQI_SCALE;
  const unsigned saturated = scaled > UINT8_MAX ? UINT8_MAX : scaled;
  return phr < LQI_MIN_PHR ? uint8_t{0} : static_cast<uint8_t>(saturated);
}

/// The FCS a host expects behind the payload of a received frame (spec §4: `rx` carries the PSDU
/// including the FCS), which the radio does not store: the CRC-16/KERMIT of the @p payload_len bytes
/// at @p payload when the hardware found the FCS good (it then equals the received one), and that
/// value inverted when it did not, because the received bytes are not kept and a host that checks the
/// FCS itself must still find it wrong.
uint16_t reconstruct_fcs(const uint8_t *payload, size_t payload_len, bool fcs_ok);

// === Receive events ===

/// One thing the RADIO handler reports to the core for the receive events it found pending (rx_plan()).
enum class RxStep : uint8_t {
  NONE,     ///< Nothing.
  START,    ///< `FRAMESTART`: a frame arrives (`on_frame_start`).
  DELIVER,  ///< `END`: the frame in the receive buffer is complete (`on_frame_end`).
  LOST,     ///< A frame the core cannot be given (`on_frame_lost`): the core counts it dropped.
};

/// The steps of one handler pass, in the order the handler takes them.
struct RxPlan {
  RxStep first{RxStep::NONE};   ///< Taken first.
  RxStep second{RxStep::NONE};  ///< Taken second; NONE when the pass has one step.
};

/// What the handler does with the `FRAMESTART` and `END` events it found set (they are flags: a second event before
/// the handler clears one is not seen). The order is the point. `END -> START` restarts the receiver at the end of
/// every frame, so the next frame's PHR lands in the receive buffer the handler is about to read. `END` of the open
/// frame and `FRAMESTART` of the next one pending together therefore mean the buffer no longer holds the open frame:
/// it is counted lost, and the next frame starts. A `FRAMESTART` ignored while a frame is open would lose the next
/// frame's start, and its `END` would reach the core with no frame open.
/// @param frame_active the core was told of a frame start that has not ended.
/// @param framestart_pending the `FRAMESTART` event was set.
/// @param end_pending the `END` event was set.
constexpr RxPlan rx_plan(bool frame_active, bool framestart_pending, bool end_pending) {
  if (!framestart_pending) {
    if (!end_pending)
      return {};
    return {frame_active ? RxStep::DELIVER : RxStep::LOST, RxStep::NONE};
  }
  if (frame_active)
    return {RxStep::LOST, RxStep::START};  // the open frame ended (END) or never did; either way it is gone
  return {RxStep::START, end_pending ? RxStep::DELIVER : RxStep::NONE};
}

/// True when the frame the handler is delivering may have been overwritten while it read it, or when what it read is
/// not this frame's. Checked after the buffer, the stamp and the RSSI sample were read; each part is one way the next
/// frame reaches them (the stamp and the RSSI sample are taken 32 µs before the PHR reaches RAM):
/// - the next frame's SFD has stamped the clock again since the handler took the stamp of this frame (@p stamp_us
///   at its start, @p captured_us now);
/// - its PHR is in RAM (@p framestart_pending);
/// - the handler took the stamp only after the next frame's SFD, so the stamp is not this frame's: the clock capture
///   of the `END` being delivered (@p end_us) is then older than the stamp, because this frame ended before the next
///   one's SFD.
///
/// The rule uses the `END` event alone, which the handler is serving, and its own clock capture, so it does not depend
/// on the order in which a frame's `PHYEND` and `END` come on receive. Read the flag first and the capture after it:
/// the capture is then this `END`'s or a later one's, and a later one is newer than any stamp still in question.
/// @param stamp_us the clock stamp taken for the frame at its start.
/// @param captured_us the stamp the clock holds now.
/// @param framestart_pending the `FRAMESTART` event of a later frame was set.
/// @param end_us the clock capture of the `END` event, read after the handler saw the flag set.
constexpr bool rx_frame_overwritten(uint32_t stamp_us, uint32_t captured_us, bool framestart_pending, uint32_t end_us) {
  return captured_us != stamp_us || framestart_pending || core::is_before(end_us, stamp_us);
}

/// The `t_us` of a frame the handler reports lost (`on_frame_lost`): the SFD stamp of that frame, so the `rx_abort`
/// never carries a later time than the `frame_start` or `rx` of the frame after it (event times on one radio never run
/// backwards). An open frame has the stamp taken at its start (@p stamp_us); a frame whose start was never reported has
/// only the stamp the clock holds now (@p captured_us), which is its own or a later frame's, and so still no later
/// than anything reported after it.
constexpr uint32_t lost_frame_t_us(bool frame_active, uint32_t stamp_us, uint32_t captured_us) {
  return frame_active ? stamp_us : captured_us;
}

// === The register the END capture and the clear-channel check share ===

/// Owns the one capture/compare register of the clock timer that both the clock capture of a frame's `END` and the
/// RXEN compare of a clear-channel check use (`ClockChannel::RX_END` is `ClockChannel::CCA_RXEN`), so that the two
/// never write it together, and says whether a value read from it is a real `END` capture.
///
/// The rule, in one place: **while the check's compare is armed the END-capture PPI channel is off, and it is switched
/// on again only when the compare has fired or been cancelled.** The sequences below are the only code that switches
/// that channel or writes the register, so the order of the hardware steps is fixed here and not in each caller:
/// - arm_compare(): the channel off, read back (the write has taken effect), then the compare value written. An `END`
///   before the channel is off may capture into the register, and the compare value overwrites it; an `END` after it
///   is not captured, so it cannot move the compare.
/// - enable_capture(): refused while the compare is armed; otherwise a marker (the time of the call) is written, then
///   the channel switched on, so a capture can only follow the marker.
/// - cancel_compare() and compare_done(): the compare stops being armed. compare_done() does so only when the compare
///   event is set; a compare that has not fired stays armed and the capture stays off, so frames are counted lost
///   and never read against a register that holds a compare.
///
/// **The capture never costs a transmission time.** A strobe slot whose gap is no longer than the radio's lead
/// (a 32-byte frame every 1340 µs) is armed at its earliest start: from the core's clock reading to the armed
/// transmitter the handler that ends a slot has the core's 20 µs arming margin, and the last of it, from the TXEN
/// compare to the chain that starts the transmitter, is as little as MIN_ARM_US. The sequences therefore take no
/// hardware step when the capture is off already (disable_capture()), and the port switches the capture on only once a
/// transmission has ended and the receiver follows (not while arming a transmission that asked for `then_rx`).
///
/// A frame whose `END` set its flag while the channel was off has no capture of its own. The register then holds the
/// compare value, an older capture or the marker, and the frame guard must not read it: capture_valid() is false
/// while the channel is off, and for a value equal to the marker, which no `END` since enable_capture() has written.
/// The frame is then counted lost. A real capture equals the marker only if the `END` fell on the very microsecond
/// of the enable, or on that microsecond again after the 32-bit clock wrapped (every 2^32 µs, about 71.6 minutes, of
/// listening with no new enable); that frame is counted lost too, the safe error.
///
/// Templated on the hardware so that the host tests run the same sequences on a model of the register and the PPI
/// channel. A `Hw` provides `end_capture_ppi(bool on)` (the PPI channel `RADIO.END` -> `TIMER.CAPTURE[RX_END]`),
/// `settle()` (reads the PPI enable register back, so the write has taken effect before the next step),
/// `write_register(uint32_t)` (`TIMER.CC[RX_END]`) and `compare_event_set()` (`TIMER.EVENTS_COMPARE[CCA_RXEN]`).
class EndCaptureGate {
 public:
  /// Arms the check's compare for @p rxen_us: the capture channel is off before the register is written.
  template<class Hw> void arm_compare(Hw &hw, uint32_t rxen_us) {
    compare_armed_ = true;
    disable_capture(hw);
    hw.write_register(rxen_us);
  }

  /// The check's compare is no longer pending: it was cancelled. The capture channel stays off until enable_capture().
  void cancel_compare() { compare_armed_ = false; }

  /// The check's energy detect ended, so its compare has fired (the energy detect starts after the receiver does).
  /// Releases the register only if the compare event confirms it; a compare that did not fire stays armed.
  template<class Hw> void compare_done(Hw &hw) {
    if (hw.compare_event_set())
      compare_armed_ = false;
  }

  /// Switches the END capture on from @p now_us, unless the compare is armed.
  /// @return whether it is on: false means the register still belongs to the compare and nothing was touched.
  template<class Hw> bool enable_capture(Hw &hw, uint32_t now_us) {
    if (compare_armed_)
      return false;
    marker_us_ = now_us;
    hw.write_register(marker_us_);
    hw.end_capture_ppi(true);
    capture_on_ = true;
    return true;
  }

  /// Switches the END capture off, and waits until the switch has taken effect. Does nothing when the capture is off
  /// already: a strobe's slots are sent with it off, and the PPI write and its read-back are then not spent in the
  /// arming margin of the next slot (see the class text).
  template<class Hw> void disable_capture(Hw &hw) {
    if (!capture_on_)
      return;
    switch_off_(hw);
  }

  /// The state at start-up, which nothing is known of: the channel off and read back, no compare armed.
  template<class Hw> void reset(Hw &hw) {
    compare_armed_ = false;
    switch_off_(hw);
  }

  /// True while the register is armed as the check's compare.
  [[nodiscard]] bool compare_armed() const { return compare_armed_; }
  /// True while the END capture channel is on.
  [[nodiscard]] bool capture_on() const { return capture_on_; }

  /// Whether @p register_us, read from the register after an `END` flag, is a clock capture of an `END` since the
  /// channel was switched on. False when the channel is off (the register is the compare's or stale) or when nothing
  /// has been written since the marker.
  [[nodiscard]] bool capture_valid(uint32_t register_us) const { return capture_on_ && register_us != marker_us_; }

 private:
  /// The PPI write and its read-back, unconditionally.
  template<class Hw> void switch_off_(Hw &hw) {
    hw.end_capture_ppi(false);
    hw.settle();
    capture_on_ = false;
  }

  bool compare_armed_{false};  ///< The register holds a clear-channel check's compare that has not fired.
  bool capture_on_{false};     ///< The PPI channel of the END capture is on.
  uint32_t marker_us_{0};      ///< What enable_capture() wrote: the register holds it until an `END` is captured.
};

// === Frames of a transmission train, counted by the radio itself ===

/// Compares the frames a train asked the radio to send with the `END` events the radio raised for them, which a
/// hardware counter keeps independently of the handler. A strobe's frames are armed one by one, and the core counts a
/// frame sent when its `PHYEND` is handled; a counter that the handler does not touch shows whether every frame the
/// port armed really ended. A development build reports it (`tx ends N of M`).
///
/// A train starts with a transmission that is not armed from the end of the frame before it. At each `PHYEND` the
/// frame that ended has had its `END` (a transmission's `END` comes about a symbol before its `PHYEND`), so the
/// hardware has counted as many ends as frames were armed; fewer is a shortfall.
///
/// The counter counts every `END` of the radio, received frames included, and is never switched. Between a train's
/// begin() and its last frame_ended() the radio only transmits: a strobe's slots ask for no receiver, a clear-channel
/// check starts none that could end a frame, and the receiver of a `then_rx` main frame starts after the `PHYEND` its
/// frame_ended() is read at. A frame being received when the train is armed is abandoned by the disable that arms it,
/// a few µs after begin(); an `END` that lands in between counts one end too many and can hide one missing.
class TxTrainCount {
 public:
  /// A new train starts; @p hw_ends_total is the hardware counter now.
  void begin(uint32_t hw_ends_total) {
    armed_ = 0;
    hw_at_begin_ = hw_ends_total;
    hw_ends_ = 0;
    ended_armed_ = 0;
  }

  /// A frame of the train was armed.
  void frame_armed() { armed_++; }

  /// A frame's `PHYEND` was handled. @p hw_ends_total is the hardware counter now, read before the next frame can end;
  /// @p armed_at_end is armed() as it was when this frame ended, before the handler armed the next one.
  void frame_ended(uint32_t hw_ends_total, uint32_t armed_at_end) {
    hw_ends_ = hw_ends_total - hw_at_begin_;
    ended_armed_ = armed_at_end;
    largest_shortfall_ = std::max(largest_shortfall_, shortfall_now());
  }

  /// Frames armed since the train began.
  [[nodiscard]] uint32_t armed() const { return armed_; }
  /// `END` events the hardware counted for the train, as of the last frame_ended().
  [[nodiscard]] uint32_t hw_ends() const { return hw_ends_; }
  /// How many of the frames armed when the last frame ended the hardware has not counted an `END` for.
  [[nodiscard]] uint32_t shortfall_now() const { return ended_armed_ > hw_ends_ ? ended_armed_ - hw_ends_ : 0; }
  /// The largest shortfall any frame_ended() saw, across trains.
  [[nodiscard]] uint32_t largest_shortfall() const { return largest_shortfall_; }

 private:
  uint32_t armed_{0};              ///< Frames armed in this train.
  uint32_t hw_at_begin_{0};        ///< The hardware counter when the train began.
  uint32_t hw_ends_{0};            ///< Ends counted in this train as of the last frame_ended().
  uint32_t ended_armed_{0};        ///< Frames armed when the last frame_ended() frame ended.
  uint32_t largest_shortfall_{0};  ///< The largest shortfall seen, across trains.
};

// === RSSI ===

/// The bits of register `RSSISAMPLE` that carry the value (bits 6..0).
static constexpr uint8_t RSSISAMPLE_MASK = 0x7F;

/// The signal strength in dBm for a value of register `RSSISAMPLE`: the register holds the
/// magnitude, so the strength is its negative (0 .. -127 dBm, 1 dB steps).
constexpr int8_t rssi_dbm(uint8_t rssisample) {
  return static_cast<int8_t>(-static_cast<int>(rssisample & RSSISAMPLE_MASK));
}

// === Energy detect (register EDSAMPLE) ===

/// The offset of the energy detect's conversion to dBm: the level of `EDSAMPLE` 0, in dBm (`ED_RSSIOFFS`,
/// product specification, electrical specification of the RADIO).
static constexpr int ED_RSSIOFFS_DBM = -92;

/// The signal strength in dBm for a value of register `EDSAMPLE` (`EDLVL`, bits 7..0): one dB per count above
/// `ED_RSSIOFFS`, saturating at the range of an int8_t. The RADIO chapter's equation multiplies by
/// `ED_RSSISCALE` (4); that factor maps a sample to the IEEE 802.15.4 energy scale of 0..255, not to dB. Nordic's
/// erratum for revision 1 corrects the chapter, and Nordic's 802.15.4 driver converts the same way; on the bench the
/// -63 dBm carrier of check C15 (an estimate from the path loss) read 22 counts, -70 dBm.
constexpr int8_t ed_dbm(uint8_t edlvl) {
  const int dbm = ED_RSSIOFFS_DBM + edlvl;
  return static_cast<int8_t>(dbm > INT8_MAX ? INT8_MAX : dbm);
}

// === TX power (register TXPOWER) ===

/// A TX power step as applied.
struct TxPowerStep {
  int8_t dbm{0};   ///< The step's output power, in dBm.
  uint8_t reg{0};  ///< The value for register `TXPOWER` (the power as an s8, two's complement).
};

/// The step for a requested power: the highest step not above @p requested_dbm, or the lowest
/// step when the request is below it, and the highest for a request above it. It never rounds up,
/// so the radio never emits more than the host allowed (the 2.4 GHz limit is the host's to keep).
/// The steps are +8, +7, +6, +5, +4, +3, +2, 0, -4, -8, -12, -16, -20 and -40 dBm.
TxPowerStep apply_tx_power(int requested_dbm);

// === Frequency (register FREQUENCY) ===

/// The value for register `FREQUENCY` (with `MAP = Default`) for a channel centre: MHz above
/// 2400. The caller passes only channel centres (`ieee802154::is_channel_centre`), which are whole
/// MHz.
uint8_t frequency_register(uint32_t freq_hz);

// === Reset cause (register RESETREAS) ===

/// Bits of register `RESETREAS` (product specification, POWER).
namespace resetreas {
static constexpr uint32_t RESETPIN = 1U << 0;  ///< Reset from the pin.
static constexpr uint32_t DOG = 1U << 1;       ///< Watchdog reset.
static constexpr uint32_t SREQ = 1U << 2;      ///< Soft reset through `AIRCR.SYSRESETREQ`.
static constexpr uint32_t LOCKUP = 1U << 3;    ///< CPU lockup reset.
}  // namespace resetreas

/// The Bridle `reset_cause` for the value of `RESETREAS` read after boot. Power-on and brown-out
/// leave the register empty, so both report `power_on`; brown-out cannot be told apart. Where
/// several bits are set the first that applies wins, in the order watchdog (a `DOG` or `LOCKUP`
/// reset is a recovery from a hang), soft, pin.
bridle::ResetCause reset_cause_from_resetreas(uint32_t resetreas);

}  // namespace kite::models::nrf52840
