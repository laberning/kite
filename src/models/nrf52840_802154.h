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
#include "hal/radio_hal.h"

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
static constexpr uint16_t STROBE_JITTER_US = 5;

/// The radio's descriptor: one 802.15.4 radio, channel centres 2405..2480 MHz (spec §1),
/// `max_payload` 125 (a 127-byte PSDU minus the FCS the radio appends), TX power -40..+8 dBm.
/// Capabilities: `strobe`, `scheduled_tx`, `rx_scan` and `cca`; no antenna diversity or FEM control (the
/// nRF52840 has neither). The preamble is the profile's fixed one, so `max_preamble_bytes` is 0.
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
