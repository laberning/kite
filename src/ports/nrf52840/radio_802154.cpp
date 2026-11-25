/// @file radio_802154.cpp
/// @brief The nRF52840 802.15.4 radio port.
/// @ingroup kite_ports

#include "ports/nrf52840/radio_802154.h"

#include "core/codec/crc16.h"
#include "core/critical_section.h"
#include "core/time.h"
#include "models/nrf52840_802154.h"
#include "ports/nrf52840/peripherals.h"

#include <Arduino.h>

#include <algorithm>
#include <cstring>

namespace kite::ports::nrf52840 {

namespace {

namespace model = models::nrf52840;
namespace ieee = core::ieee802154;

NRF_RADIO_Type *const RADIO = NRF_RADIO;      ///< The radio's registers.
NRF_TIMER_Type *const TIMER = clock_timer();  ///< The clock timer.

// === Shortcuts ===
// Each is "the event on the left starts the task on the right with no CPU in between".

constexpr uint32_t SHORT_READY_START = RADIO_SHORTS_READY_START_Msk;  ///< Ramp-up done: begin receiving or sending.
constexpr uint32_t SHORT_END_START = RADIO_SHORTS_END_START_Msk;      ///< Frame received: listen for the next one.
constexpr uint32_t SHORT_PHYEND_DISABLE = RADIO_SHORTS_PHYEND_DISABLE_Msk;  ///< Last bit sent: switch off.
constexpr uint32_t SHORT_DISABLED_RXEN = RADIO_SHORTS_DISABLED_RXEN_Msk;  ///< Switched off: ramp up the receiver again.
constexpr uint32_t SHORT_ADDRESS_RSSISTART =
    RADIO_SHORTS_ADDRESS_RSSISTART_Msk;  ///< SFD seen: sample the signal strength.

/// While receiving. `DISABLED -> RXEN` is part of it so a retune is "write the new frequency,
/// disable": the disable ends in the receiver coming back on it (see Radio802154).
constexpr uint32_t RX_SHORTS = SHORT_READY_START | SHORT_END_START | SHORT_ADDRESS_RSSISTART | SHORT_DISABLED_RXEN;
/// A frame: ramp up, send, switch off.
constexpr uint32_t TX_SHORTS = SHORT_READY_START | SHORT_PHYEND_DISABLE;
/// A main frame with `then_rx`: as TX_SHORTS, then the receiver comes back on the same frequency.
constexpr uint32_t TX_THEN_RX_SHORTS = TX_SHORTS | SHORT_DISABLED_RXEN;
/// The receiver of a clear-channel check: it only has to be on, to measure. READY does not start
/// receiving: the energy detect needs a ramped-up receiver, not a frame.
constexpr uint32_t CCA_SHORTS = 0;

/// Bits of `INTENSET`/`INTENCLR` the radio's handler serves all the time.
constexpr uint32_t INTERRUPTS =
    RADIO_INTENSET_FRAMESTART_Msk | RADIO_INTENSET_END_Msk | RADIO_INTENSET_PHYEND_Msk | RADIO_INTENSET_DISABLED_Msk;
/// The energy-detect interrupt, on only during a clear-channel check.
constexpr uint32_t CCA_INTERRUPT = RADIO_INTENSET_EDEND_Msk;

/// The PPI channels that stay enabled: the SFD and PHYEND timestamp captures.
constexpr uint32_t PPI_CHANNELS_ALWAYS_ON = (1UL << PpiChannel::SYNC) | (1UL << PpiChannel::PHY_END);
/// The PPI channel of a timed transmission: the timer compare starts the transmitter.
constexpr uint32_t PPI_TX_CHAIN = 1UL << PpiChannel::TX_START;
/// The PPI channels of a clear-channel check: the timer compares start the receiver and the energy detect.
constexpr uint32_t PPI_CCA_CHAIN = (1UL << PpiChannel::CCA_RXEN) | (1UL << PpiChannel::CCA_ED);

/// `PCNF0`: an 8-bit length field (the PHR), the 32-bit-zero preamble of 802.15.4, and the length
/// counting the FCS (spec §4 profile table; Nordic's 802.15.4 driver uses the same).
constexpr uint32_t PCNF0_VALUE = (8UL << RADIO_PCNF0_LFLEN_Pos) | (RADIO_PCNF0_PLEN_32bitZero << RADIO_PCNF0_PLEN_Pos) |
                                 (RADIO_PCNF0_CRCINC_Include << RADIO_PCNF0_CRCINC_Pos);
/// `PCNF1`: frames up to the maximum PSDU, little-endian, no whitening, no address.
constexpr uint32_t PCNF1_VALUE =
    (ieee::MAX_PSDU << RADIO_PCNF1_MAXLEN_Pos) | (RADIO_PCNF1_ENDIAN_Little << RADIO_PCNF1_ENDIAN_Pos);
/// `CRCCNF`: a 2-byte CRC over the whole PSDU, the PHR excluded (`SKIPADDR = Ieee802154`).
constexpr uint32_t CRCCNF_VALUE =
    (RADIO_CRCCNF_LEN_Two << RADIO_CRCCNF_LEN_Pos) | (RADIO_CRCCNF_SKIPADDR_Ieee802154 << RADIO_CRCCNF_SKIPADDR_Pos);
/// `CRCCNF` with the hardware CRC off: the radio sends the number of bytes the PHR says, from RAM, and
/// appends nothing, which is how a frame carries an FCS the software computed (the development param).
constexpr uint32_t CRCCNF_OFF_VALUE = (RADIO_CRCCNF_LEN_Disabled << RADIO_CRCCNF_LEN_Pos) |
                                      (RADIO_CRCCNF_SKIPADDR_Ieee802154 << RADIO_CRCCNF_SKIPADDR_Pos);
/// `CRCPOLY`: the ITU-T CRC-16 polynomial x^16 + x^12 + x^5 + 1 the FCS uses; with `CRCINIT` 0 this
/// is the FCS of IEEE 802.15.4.
constexpr uint32_t CRC_POLYNOMIAL = 0x11021;
/// `CRCINIT`: the FCS of IEEE 802.15.4 starts from zero.
constexpr uint32_t CRC_INITIAL = 0;

/// The smallest PHR value: the FCS alone.
constexpr uint8_t PHR_MIN = ieee::FCS_LEN;
/// The largest PHR value: a full PSDU.
constexpr uint8_t PHR_MAX = ieee::MAX_PSDU;

/// How long after a frame's planned end a transmission may stay unfinished before it counts as
/// failed to start, in µs: the radio never started it (a missed TXEN) or never ended it.
constexpr uint32_t TX_GUARD_US = 2000;

/// How long begin() waits for the crystal oscillator, in µs; it starts in well under a millisecond.
constexpr uint32_t HFXO_START_TIMEOUT_US = 5000;

/// The radio the handler reaches; set by begin().
Radio802154 *active_radio = nullptr;

/// The radio's state register (`RADIO_STATE_STATE_*`).
uint32_t radio_state() { return RADIO->STATE & RADIO_STATE_STATE_Msk; }

/// True while the radio is switched off.
bool radio_disabled() { return radio_state() == RADIO_STATE_STATE_Disabled; }

/// True while the radio is on its way to being switched off: a DISABLED event is already coming.
bool radio_disabling() {
  const uint32_t state = radio_state();
  return state == RADIO_STATE_STATE_RxDisable || state == RADIO_STATE_STATE_TxDisable;
}

/// Switches the radio off unless it is off or about to be; the DISABLED event follows in both
/// other cases.
void request_disable() {
  if (!radio_disabled() && !radio_disabling())
    RADIO->TASKS_DISABLE = 1;
}

/// Connects @p event to @p task through PPI channel @p channel.
template<class Event, class Task> void connect(uint32_t channel, const Event &event, const Task &task) {
  NRF_PPI->CH[channel].EEP = reinterpret_cast<uint32_t>(&event);
  NRF_PPI->CH[channel].TEP = reinterpret_cast<uint32_t>(&task);
}

/// Clears the radio's events a new state must not see old.
void clear_events() {
  RADIO->EVENTS_END = 0;
  RADIO->EVENTS_PHYEND = 0;
  RADIO->EVENTS_DISABLED = 0;
  RADIO->EVENTS_FRAMESTART = 0;
  RADIO->EVENTS_RSSIEND = 0;
  RADIO->EVENTS_EDEND = 0;
}

/// True when the high-frequency crystal oscillator is the running clock source, which the radio needs.
bool hfxo_running() {
  return (NRF_CLOCK->HFCLKSTAT & (CLOCK_HFCLKSTAT_SRC_Msk | CLOCK_HFCLKSTAT_STATE_Msk)) ==
         ((CLOCK_HFCLKSTAT_SRC_Xtal << CLOCK_HFCLKSTAT_SRC_Pos) |
          (CLOCK_HFCLKSTAT_STATE_Running << CLOCK_HFCLKSTAT_STATE_Pos));
}

}  // namespace

Radio802154::Radio802154(hal::PlatformHal &clock) : clock_(clock), info_(model::radio_info()) {}

void Radio802154::begin() {
  if (!hfxo_running()) {
    NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
    NRF_CLOCK->TASKS_HFCLKSTART = 1;
    const uint32_t started_us = clock_.now_us();
    while (!hfxo_running() && core::elapsed_us(started_us, clock_.now_us()) < HFXO_START_TIMEOUT_US) {
    }
  }

  RADIO->MODE = RADIO_MODE_MODE_Ieee802154_250Kbit << RADIO_MODE_MODE_Pos;
  // Fast ramp-up: 40 µs instead of 130 µs, which the strobe period and the 300 µs reply window need.
  // DTX = Center is what the radio sends when it has no more data to modulate.
  RADIO->MODECNF0 =
      (RADIO_MODECNF0_RU_Fast << RADIO_MODECNF0_RU_Pos) | (RADIO_MODECNF0_DTX_Center << RADIO_MODECNF0_DTX_Pos);
  RADIO->PCNF0 = PCNF0_VALUE;
  RADIO->PCNF1 = PCNF1_VALUE;
  RADIO->CRCCNF = CRCCNF_VALUE;
  RADIO->CRCPOLY = CRC_POLYNOMIAL;
  RADIO->CRCINIT = CRC_INITIAL;
  RADIO->SFD = ieee::DEFAULT_SFD;
  RADIO->TXPOWER = model::apply_tx_power(0).reg;
  RADIO->SHORTS = 0;

  // The timestamps: the clock is captured by hardware at the SFD and at the end of every frame, so
  // interrupt latency never enters them.
  connect(PpiChannel::SYNC, RADIO->EVENTS_ADDRESS, TIMER->TASKS_CAPTURE[ClockChannel::SYNC]);
  connect(PpiChannel::PHY_END, RADIO->EVENTS_PHYEND, TIMER->TASKS_CAPTURE[ClockChannel::PHY_END]);
  // The timed starts.
  connect(PpiChannel::TX_START, TIMER->EVENTS_COMPARE[ClockChannel::TX_START], RADIO->TASKS_TXEN);
  connect(PpiChannel::CCA_RXEN, TIMER->EVENTS_COMPARE[ClockChannel::CCA_RXEN], RADIO->TASKS_RXEN);
  connect(PpiChannel::CCA_ED, TIMER->EVENTS_COMPARE[ClockChannel::TX_START], RADIO->TASKS_EDSTART);
  NRF_PPI->CHENCLR = PPI_TX_CHAIN | PPI_CCA_CHAIN;
  NRF_PPI->CHENSET = PPI_CHANNELS_ALWAYS_ON;

  clear_events();
  RADIO->INTENCLR = ~0UL;
  RADIO->INTENSET = INTERRUPTS;
  active_radio = this;
  NVIC_SetPriority(RADIO_IRQn, Allocation::RADIO_PRIORITY);
  NVIC_ClearPendingIRQ(RADIO_IRQn);
  NVIC_EnableIRQ(RADIO_IRQn);
}

void Radio802154::poll() {
  if (!hfxo_running()) {
    NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
    NRF_CLOCK->TASKS_HFCLKSTART = 1;
    hfxo_restarts_++;
  }
  if (rssi_requested_) {
    const core::CriticalSection section(clock_);
    // Again inside: the core's reading deadline runs from a timer interrupt and may have idled the radio meanwhile,
    // which drops the request; taking it anyway would answer a reading the core has already ended with a fault.
    if (rssi_requested_)
      take_rssi_if_due_();
  }
  // A transmission whose TXEN was missed, or whose clear-channel check never ended, would leave
  // the core waiting for a `tx_done` for ever. The state is shared with the interrupt, so look and
  // act inside the core's critical section.
  if (mode_ != Mode::TX && mode_ != Mode::CCA)
    return;
  const core::CriticalSection section(clock_);
  if ((mode_ == Mode::TX || mode_ == Mode::CCA) && core::is_before(tx_deadline_us_, clock_.now_us())) {
    idle();
    events_->on_radio_fault(index_, FAULT_TX_DID_NOT_START);
  }
}

void Radio802154::attach(hal::CoreEvents *events, uint8_t index) {
  events_ = events;
  index_ = index;
}

void Radio802154::set_profile(bridle::PhyProfile /*profile*/) {
  // The only profile is IEEE 802.15.4; its params go back to their defaults (spec §4).
  set_sfd(ieee::DEFAULT_SFD);
  set_tx_power(0);
}

void Radio802154::set_sfd(uint8_t sfd) { RADIO->SFD = sfd; }

int8_t Radio802154::set_tx_power(int8_t requested_dbm) {
  const model::TxPowerStep step = model::apply_tx_power(requested_dbm);
  RADIO->TXPOWER = step.reg;  // decision point: the next TXEN
  return step.dbm;
}

// === Scheduling ===

void Radio802154::restore_crc_() {
  if (crc_overridden_) {
    RADIO->CRCCNF = CRCCNF_VALUE;
    crc_overridden_ = false;
  }
}

void Radio802154::cancel_scheduled_() {
  restore_crc_();
  NRF_PPI->CHENCLR = PPI_TX_CHAIN | PPI_CCA_CHAIN;
  RADIO->INTENCLR = CCA_INTERRUPT;
  awaiting_disabled_ = false;
}

void Radio802154::set_receive_shorts_() { RADIO->SHORTS = RX_SHORTS; }

void Radio802154::start_receiver_(uint32_t freq_hz) {
  freq_hz_ = freq_hz;
  frame_active_ = false;
  listen_asked_us_ = clock_.now_us();                         // the settle of a reading counts from here
  RADIO->FREQUENCY = model::frequency_register(freq_hz);      // decision point: the next RXEN
  RADIO->PACKETPTR = reinterpret_cast<uint32_t>(rx_buffer_);  // decision point: the next START
  clear_events();
  set_receive_shorts_();
  if (radio_disabled()) {
    RADIO->TASKS_RXEN = 1;
  } else {
    // From any other state: the disable ends in DISABLED, and the shortcut turns that into RXEN on
    // the frequency written above. A frame in progress is abandoned.
    request_disable();
  }
}

void Radio802154::idle() {
  cancel_scheduled_();
  mode_ = Mode::IDLE;
  frame_active_ = false;
  rssi_requested_ = false;  // a reading needs a listening receiver; the core answers its own open one
  RADIO->SHORTS = 0;        // before the disable: DISABLED -> RXEN must not bring the receiver back
  request_disable();
}

void Radio802154::receive(uint32_t freq_hz) {
  cancel_scheduled_();
  mode_ = Mode::RX;
  start_receiver_(freq_hz);
}

void Radio802154::request_rssi() {
  // The reading is not taken here. After a retune or a transmission the receiver first goes through the disable of the
  // old frequency and the ramp-up, and the RSSI needs model::RSSI_SETTLE_US more before it shows the level of the new
  // frequency (a sample taken at once read 8 to 10 dB low on the bench). Waiting that out with interrupts off would
  // stretch this command's critical section by hundreds of µs (ADR 0005's budget is 100 µs), so the request is stored
  // and poll() takes the sample once it is due. A receiver that has listened for long is due at once and answers
  // from inside this call.
  rssi_requested_ = true;
  take_rssi_if_due_();
  if constexpr (model::RSSI_SPIN) {
    // Measuring build only: sample at the settle exactly instead of on the next pass (model::RSSI_SPIN).
    const uint32_t started_us = clock_.now_us();
    while (rssi_requested_ && core::elapsed_us(started_us, clock_.now_us()) < model::RSSI_SPIN_CAP_US)
      take_rssi_if_due_();
  }
}

void Radio802154::take_rssi_if_due_() {
  const uint32_t state = radio_state();
  const bool listening = state == RADIO_STATE_STATE_Rx || state == RADIO_STATE_STATE_RxIdle;
  switch (model::rssi_step(listen_asked_us_, clock_.now_us(), listening)) {
    case model::RssiStep::WAIT:
      return;
    case model::RssiStep::FAULT:
      rssi_requested_ = false;
      events_->on_radio_fault(index_, FAULT_RSSI_NOT_MEASURED);
      return;
    case model::RssiStep::SAMPLE:
      break;
  }
  rssi_requested_ = false;
  // The sample takes RSSIPERIOD (0.25 µs by the product specification); the wait is a bound, not the expected time.
  RADIO->EVENTS_RSSIEND = 0;
  RADIO->TASKS_RSSISTART = 1;
  if (!model::wait_for([] { return RADIO->EVENTS_RSSIEND != 0; }, model::MIN_ARM_US,
                       [this] { return clock_.now_us(); })) {
    events_->on_radio_fault(index_, FAULT_RSSI_NOT_MEASURED);  // no sample: RSSISAMPLE still holds an earlier one
    return;
  }
  events_->on_rssi(index_, model::rssi_dbm(static_cast<uint8_t>(RADIO->RSSISAMPLE)));
}

// === Transmitting ===

void Radio802154::transmit(const hal::TxRequest &request) {
  // The PHR counts the FCS the radio appends after the payload.
  tx_buffer_[0] = static_cast<uint8_t>(request.len + ieee::FCS_LEN);
  std::memcpy(&tx_buffer_[1], request.psdu, request.len);
  freq_hz_ = request.freq_hz;
  tx_then_rx_ = request.then_rx;
  cca_threshold_dbm_ = request.cca_threshold_dbm;
  cancel_scheduled_();
  frame_active_ = false;
  if (test_fcs_xor_ != 0) {
    // Development builds: this frame carries a wrong FCS. The PHR already counts the two FCS bytes;
    // they are computed here, XORed with the mask, and the radio's own CRC is off for this frame.
    const uint16_t fcs = static_cast<uint16_t>(codec::crc16_kermit(request.psdu, request.len) ^ test_fcs_xor_);
    tx_buffer_[1 + request.len] = static_cast<uint8_t>(fcs & 0xFF);
    tx_buffer_[2 + request.len] = static_cast<uint8_t>(fcs >> 8);
    RADIO->CRCCNF = CRCCNF_OFF_VALUE;
    crc_overridden_ = true;
    test_fcs_xor_ = 0;
  }
  RADIO->FREQUENCY = model::frequency_register(request.freq_hz);  // decision point: the next TXEN or RXEN

  const uint32_t now_us = clock_.now_us();
  if (request.cca) {
    const model::CcaPlan plan = model::plan_cca(request.start_us, now_us);
    mode_ = Mode::CCA;
    tx_start_us_ = plan.start_us;
    tx_txen_us_ = plan.txen_us;
    tx_deadline_us_ = plan.start_us + ieee::tx_airtime_us(request.len) + TX_GUARD_US;
    // The receiver comes up at rxen_us (RXEN through PPI), the energy detect starts at ed_us and runs
    // ED_WINDOW_US, and the EDEND interrupt decides.
    RADIO->PACKETPTR = reinterpret_cast<uint32_t>(rx_buffer_);
    RADIO->EDCNT = model::ED_COUNT_REGISTER;
    TIMER->CC[ClockChannel::CCA_RXEN] = plan.rxen_us;
    TIMER->CC[ClockChannel::TX_START] = plan.ed_us;
    TIMER->EVENTS_COMPARE[ClockChannel::CCA_RXEN] = 0;
    TIMER->EVENTS_COMPARE[ClockChannel::TX_START] = 0;
    RADIO->SHORTS = 0;
    clear_events();
    request_disable();  // done long before rxen_us: the core allows at least ramp-up + margin
    RADIO->SHORTS = CCA_SHORTS;
    RADIO->INTENSET = CCA_INTERRUPT;
    NRF_PPI->CHENSET = PPI_CCA_CHAIN;
    return;
  }

  const model::TxPlan plan = model::plan_tx(request.start_us, now_us);
  mode_ = Mode::TX;
  tx_start_us_ = plan.start_us;
  tx_deadline_us_ = plan.start_us + ieee::tx_airtime_us(request.len) + TX_GUARD_US;
  arm_transmit_(plan.txen_us);
}

void Radio802154::arm_transmit_(uint32_t txen_us) {
  tx_txen_us_ = txen_us;
  RADIO->PACKETPTR = reinterpret_cast<uint32_t>(tx_buffer_);  // decision point: the START after TXEN
  TIMER->CC[ClockChannel::TX_START] = txen_us;
  TIMER->EVENTS_COMPARE[ClockChannel::TX_START] = 0;
  RADIO->SHORTS = 0;  // the receive shortcuts must not act on the disable below
  // Events first, state second: a DISABLED that arrives after the clear is kept, and one that
  // arrived before it shows as the disabled state, so none is lost.
  clear_events();
  if (radio_disabled()) {
    RADIO->SHORTS = tx_then_rx_ ? TX_THEN_RX_SHORTS : TX_SHORTS;
  } else {
    // The shortcuts of the frame are set when DISABLED arrives (on_disabled_for_transmit_()), so
    // that the disable ends in a radio that is off and not in the receiver again.
    awaiting_disabled_ = true;
    request_disable();
  }
  NRF_PPI->CHENSET = PPI_TX_CHAIN;
}

void Radio802154::on_disabled_for_transmit_() {
  awaiting_disabled_ = false;
  RADIO->SHORTS = tx_then_rx_ ? TX_THEN_RX_SHORTS : TX_SHORTS;
  // The disable took longer than the time left before TXEN: the compare has passed unseen (it
  // fires on equality only), so start now and report the later start.
  if (core::signed_diff_us(tx_txen_us_, clock_.now_us()) < static_cast<int32_t>(model::MIN_ARM_US) - 1) {
    NRF_PPI->CHENCLR = PPI_TX_CHAIN;
    tx_start_us_ = clock_.now_us() + model::RAMP_UP_US;
    RADIO->TASKS_TXEN = 1;
  }
}

void Radio802154::on_cca_sample_() {
  RADIO->INTENCLR = CCA_INTERRUPT;
  NRF_PPI->CHENCLR = PPI_CCA_CHAIN;
  const uint32_t state = radio_state();
  if (state != RADIO_STATE_STATE_Rx && state != RADIO_STATE_STATE_RxIdle) {
    mode_ = Mode::IDLE;
    RADIO->SHORTS = 0;
    request_disable();
    events_->on_radio_fault(index_, FAULT_CCA_NOT_MEASURED);
    return;
  }
  // EDSAMPLE is the peak over the window's periods, so a frame anywhere in it counts.
  const int8_t level_dbm = model::ed_dbm(static_cast<uint8_t>(RADIO->EDSAMPLE));
  if (level_dbm >= cca_threshold_dbm_) {
    // Busy: nothing is sent, and the radio is left idle for the core to turn to receiving if asked.
    mode_ = Mode::IDLE;
    RADIO->SHORTS = 0;
    request_disable();
    events_->on_tx_busy(index_, level_dbm);
    return;
  }
  // Clear: switch the receiver off and let the transmit chain run at txen_us.
  mode_ = Mode::TX;
  arm_transmit_(tx_txen_us_);
}

void Radio802154::on_transmit_end_() {
  const uint32_t end_us = TIMER->CC[ClockChannel::PHY_END];
  const uint32_t start_us = tx_start_us_;
  // A PHYEND that belongs to a frame the radio was still receiving when the transmission was set up
  // is older than the transmission's start.
  if (core::is_before(end_us, start_us))
    return;
  NRF_PPI->CHENCLR = PPI_TX_CHAIN;
  restore_crc_();  // before the receiver can start again, which takes at least the ramp-up
  if (tx_then_rx_) {
    // The shortcut DISABLED -> RXEN brings the receiver back on the same frequency; it needs the
    // receive buffer (named at FRAMESTART already; again here for a frame whose FRAMESTART was not seen) and the
    // receive shortcuts, which the frame just sent had no use for.
    mode_ = Mode::RX;
    listen_asked_us_ = end_us;  // the receiver comes back from the end of the frame: its RSSI settles from here
    RADIO->PACKETPTR = reinterpret_cast<uint32_t>(rx_buffer_);
    RADIO->SHORTS = RX_SHORTS;
  } else {
    mode_ = Mode::IDLE;
  }
  // Last: the core may answer by calling transmit() for the next strobe slot.
  events_->on_tx_frame_done(index_, start_us, end_us);
}

// === Receiving ===

void Radio802154::on_receive_end_() {
  frame_active_ = false;
  const uint8_t phr = rx_buffer_[0];
  const uint32_t sync_us = TIMER->CC[ClockChannel::SYNC];
  if (phr < PHR_MIN || phr > PHR_MAX) {
    // The length field is nonsense: the frame cannot be one. The core hears of it and listens afresh.
    events_->on_rx_abort(index_, sync_us, static_cast<uint8_t>(bridle::RxAbortReason::BAD_PHR));
    return;
  }
  hal::RxFrame frame;
  frame.t_us = sync_us;
  frame.freq_hz = freq_hz_;
  frame.psdu = &rx_buffer_[1];
  frame.len = phr;
  frame.rssi_dbm = model::rssi_dbm(static_cast<uint8_t>(RADIO->RSSISAMPLE));
  const bool fcs_ok = (RADIO->CRCSTATUS & RADIO_CRCSTATUS_CRCSTATUS_Msk) != 0;
  frame.crc = fcs_ok ? bridle::CrcState::OK : bridle::CrcState::BAD;
  // The radio stores the payload and then a link-quality byte, not the FCS (see "Received frames in
  // RAM" in the model); the FCS goes back in its place so `rx` carries the PSDU as the spec says.
  const size_t payload_len = phr - ieee::FCS_LEN;
  frame.lqi = model::lqi_from_register(rx_buffer_[1 + payload_len], phr);  // diagnostic only (spec §3.2)
  const uint16_t fcs = model::reconstruct_fcs(&rx_buffer_[1], payload_len, fcs_ok);
  rx_buffer_[1 + payload_len] = static_cast<uint8_t>(fcs & 0xFF);
  rx_buffer_[2 + payload_len] = static_cast<uint8_t>(fcs >> 8);
  events_->on_frame_end(index_, frame);
}

// === Interrupt ===

void Radio802154::handle_interrupt_() {
  if (RADIO->EVENTS_FRAMESTART != 0) {
    RADIO->EVENTS_FRAMESTART = 0;
    if (mode_ == Mode::RX && !frame_active_) {
      frame_active_ = true;
      const uint32_t sync_us = TIMER->CC[ClockChannel::SYNC];
      // The PHR is in RAM by FRAMESTART, so the core knows the length before the PSDU arrives.
      const uint8_t phr = rx_buffer_[0];
      events_->on_frame_start(index_, sync_us, ieee::rx_end_deadline_us(sync_us, phr), phr);
    } else if (mode_ == Mode::TX && tx_then_rx_) {
      // The transmission's START has latched its buffer, so the receive buffer can be named now, a frame's length
      // before the last bit. Left to the PHYEND interrupt, a handler held off past the receiver's ramp-up (a
      // critical section, ADR 0005) would let the shortcut chain start receiving into the transmit buffer.
      RADIO->PACKETPTR = reinterpret_cast<uint32_t>(rx_buffer_);
    }
  }
  // END is the end of the memory access (the frame is in RAM, the FCS checked): what a received frame
  // waits for. PHYEND is the last bit on the air: what a transmission ends with. A transmission's END
  // comes about a symbol earlier, and a radio switched off at END can lose the last bits.
  if (RADIO->EVENTS_END != 0) {
    RADIO->EVENTS_END = 0;
    if (mode_ == Mode::RX)
      on_receive_end_();
  }
  if (RADIO->EVENTS_PHYEND != 0) {
    RADIO->EVENTS_PHYEND = 0;
    if (mode_ == Mode::TX)
      on_transmit_end_();
  }
  if (RADIO->EVENTS_RSSIEND != 0)
    RADIO->EVENTS_RSSIEND = 0;  // the sample every received frame starts: nobody waits for it
  if (RADIO->EVENTS_EDEND != 0) {
    RADIO->EVENTS_EDEND = 0;
    if (mode_ == Mode::CCA)
      on_cca_sample_();
  }
  if (RADIO->EVENTS_DISABLED != 0) {
    RADIO->EVENTS_DISABLED = 0;
    if (awaiting_disabled_)
      on_disabled_for_transmit_();
  }
  (void) RADIO->EVENTS_DISABLED;  // read back so the cleared events are not seen again on return
}

void Radio802154::on_interrupt() {
  if (active_radio != nullptr)
    active_radio->handle_interrupt_();
}

}  // namespace kite::ports::nrf52840

extern "C" void RADIO_IRQHandler() { kite::ports::nrf52840::Radio802154::on_interrupt(); }
