/// @file nrf52840_802154.cpp
/// @brief The nRF52840 802.15.4 radio model (see the header).
/// @ingroup kite_models

#include "models/nrf52840_802154.h"

#include "core/codec/crc16.h"
#include "core/profile_802154.h"
#include "core/time.h"

#include <cstddef>

namespace kite::models::nrf52840 {

namespace {

/// The `TXPOWER` steps of the nRF52840, highest first. The register holds the power in dBm as an
/// s8, so `reg` is the two's complement of `dbm` (product specification, RADIO, TXPOWER).
constexpr TxPowerStep TX_POWER_STEPS[] = {
    {8, 0x08}, {7, 0x07},  {6, 0x06},  {5, 0x05},   {4, 0x04},   {3, 0x03},   {2, 0x02},
    {0, 0x00}, {-4, 0xFC}, {-8, 0xF8}, {-12, 0xF4}, {-16, 0xF0}, {-20, 0xEC}, {-40, 0xD8},
};

/// `FREQUENCY` counts MHz above 2400 MHz.
constexpr uint32_t FREQUENCY_BASE_HZ = 2400000000U;
/// Hz per unit of the `FREQUENCY` register.
constexpr uint32_t FREQUENCY_STEP_HZ = 1000000U;

}  // namespace

hal::RadioInfo radio_info() {
  hal::RadioInfo info;
  info.profiles = bridle::phy_profiles::IEEE802154_OQPSK_250K;
  info.band_min_hz = core::ieee802154::channel_centre_hz(core::ieee802154::CHANNEL_MIN);
  info.band_max_hz = core::ieee802154::channel_centre_hz(core::ieee802154::CHANNEL_MAX);
  info.tx_power_min_dbm = TX_POWER_STEPS[(sizeof(TX_POWER_STEPS) / sizeof(TX_POWER_STEPS[0])) - 1].dbm;
  info.tx_power_max_dbm = TX_POWER_STEPS[0].dbm;
  info.max_payload_bytes = static_cast<uint8_t>(core::ieee802154::MAX_PAYLOAD_BYTES);
  info.chip = CHIP;
  info.caps =
      bridle::radio_caps::STROBE | bridle::radio_caps::AT_TIME | bridle::radio_caps::RX_SCAN | bridle::radio_caps::CCA;
  info.ramp_up_us = RAMP_UP_US;
  info.rssi_ready_us = RSSI_READING_MAX_US;
  info.strobe_jitter_us = STROBE_JITTER_US;
  info.strobe_min_gap_us = STROBE_MIN_GAP_US;
  return info;
}

TxPowerStep apply_tx_power(int requested_dbm) {
  for (const TxPowerStep &step : TX_POWER_STEPS) {
    if (step.dbm <= requested_dbm)
      return step;
  }
  return TX_POWER_STEPS[(sizeof(TX_POWER_STEPS) / sizeof(TX_POWER_STEPS[0])) - 1];  // below the lowest step
}

TxPlan plan_tx(uint32_t start_us, uint32_t now_us) {
  TxPlan plan;
  plan.txen_us = core::add_us(start_us, -static_cast<int64_t>(RAMP_UP_US));
  if (core::signed_diff_us(plan.txen_us, now_us) < static_cast<int32_t>(MIN_ARM_US))
    plan.txen_us = now_us + MIN_ARM_US;
  plan.start_us = plan.txen_us + RAMP_UP_US;
  return plan;
}

CcaPlan plan_cca(uint32_t start_us, uint32_t now_us) {
  CcaPlan plan;
  plan.rxen_us = core::add_us(start_us, -static_cast<int64_t>(CCA_LEAD_US));
  if (core::signed_diff_us(plan.rxen_us, now_us) < static_cast<int32_t>(MIN_ARM_US + RADIO_DISABLE_US))
    plan.rxen_us = now_us + MIN_ARM_US + RADIO_DISABLE_US;
  plan.ed_us = plan.rxen_us + RAMP_UP_US + ED_SETTLE_US;
  plan.txen_us = plan.ed_us + ED_WINDOW_US + CCA_DECISION_US;
  plan.start_us = plan.txen_us + RAMP_UP_US;
  return plan;
}

uint16_t reconstruct_fcs(const uint8_t *payload, size_t payload_len, bool fcs_ok) {
  const uint16_t fcs = codec::crc16_kermit(payload, payload_len);
  return fcs_ok ? fcs : static_cast<uint16_t>(~fcs);
}

uint8_t frequency_register(uint32_t freq_hz) {
  return static_cast<uint8_t>((freq_hz - FREQUENCY_BASE_HZ) / FREQUENCY_STEP_HZ);
}

bridle::ResetCause reset_cause_from_resetreas(uint32_t resetreas) {
  if ((resetreas & (resetreas::DOG | resetreas::LOCKUP)) != 0)
    return bridle::ResetCause::WATCHDOG;
  if ((resetreas & resetreas::SREQ) != 0)
    return bridle::ResetCause::SOFT;
  if ((resetreas & resetreas::RESETPIN) != 0)
    return bridle::ResetCause::PIN;
  return bridle::ResetCause::POWER_ON;
}

}  // namespace kite::models::nrf52840
