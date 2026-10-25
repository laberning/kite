/// @file nrf52840_802154_test.cpp
/// @brief The nRF52840 model: descriptor, TX power rounding at every step boundary, register values
/// for channels 11/20/26, and every RESETREAS bit.
/// @ingroup kite_tests

#include "models/nrf52840_802154.h"

#include "core/profile_802154.h"

#include <gtest/gtest.h>

namespace {

using namespace kite::models::nrf52840;
namespace ieee = kite::core::ieee802154;

TEST(Nrf52840Model, DescriptorMatchesTheAdvertisedRadio) {
  const kite::hal::RadioInfo info = radio_info();
  EXPECT_EQ(info.profiles, bridle::phy_profiles::IEEE802154_OQPSK_250K);
  EXPECT_EQ(info.band_min_hz, 2405000000u);
  EXPECT_EQ(info.band_max_hz, 2480000000u);
  EXPECT_EQ(info.tx_power_min_dbm, -40);
  EXPECT_EQ(info.tx_power_max_dbm, 8);
  EXPECT_EQ(info.max_payload, 125);
  EXPECT_EQ(info.ramp_up_us, RAMP_UP_US);
  EXPECT_EQ(info.strobe_jitter_us, STROBE_JITTER_US);
  EXPECT_LE(info.strobe_jitter_us, 50);  // spec §11 C5 bound
}

TEST(Nrf52840Model, DescriptorCarriesTheCapsHomeIoControlRequires) {
  // spec §4 "What Home IO Control requires" for io-homecontrol 2.4 GHz.
  const uint32_t required = bridle::radio_caps::STROBE | bridle::radio_caps::RX_SCAN;
  const uint32_t caps = radio_info().caps;
  EXPECT_EQ(caps & required, required);
  EXPECT_NE(caps & bridle::radio_caps::CCA, 0u);
  EXPECT_EQ(radio_info().max_preamble_bytes, 0) << "the preamble of an 802.15.4 frame is fixed";
  EXPECT_EQ(caps & (bridle::radio_caps::ANTENNA_DIVERSITY | bridle::radio_caps::FEM_CONTROL), 0u);
}

TEST(Nrf52840Model, EveryChannelCentreIsInsideTheBand) {
  const kite::hal::RadioInfo info = radio_info();
  for (uint32_t channel = ieee::CHANNEL_MIN; channel <= ieee::CHANNEL_MAX; channel++) {
    EXPECT_GE(ieee::channel_centre_hz(channel), info.band_min_hz);
    EXPECT_LE(ieee::channel_centre_hz(channel), info.band_max_hz);
  }
}

TEST(Nrf52840Model, DeviceCapsAreBootloaderAndUsb) {
  EXPECT_EQ(DEVICE_CAPS, bridle::device_caps::BOOTLOADER | bridle::device_caps::USB_CDC);
  EXPECT_EQ(CHIP_ID, bridle::ChipId::NRF52840);
}

struct PowerCase {
  int requested;
  int8_t applied;
  uint8_t reg;
};

TEST(Nrf52840Model, TxPowerRoundsDownToAStepAtEveryBoundary) {
  const PowerCase cases[] = {
      {127, 8, 0x08},   {9, 8, 0x08},     {8, 8, 0x08},      {7, 7, 0x07},     {6, 6, 0x06},     {5, 5, 0x05},
      {4, 4, 0x04},     {3, 3, 0x03},     {2, 2, 0x02},      {1, 0, 0x00},     {0, 0, 0x00},     {-1, -4, 0xFC},
      {-3, -4, 0xFC},   {-4, -4, 0xFC},   {-5, -8, 0xF8},    {-8, -8, 0xF8},   {-9, -12, 0xF4},  {-12, -12, 0xF4},
      {-13, -16, 0xF0}, {-16, -16, 0xF0}, {-17, -20, 0xEC},  {-20, -20, 0xEC}, {-21, -40, 0xD8}, {-39, -40, 0xD8},
      {-40, -40, 0xD8}, {-41, -40, 0xD8}, {-128, -40, 0xD8},
  };
  for (const PowerCase &c : cases) {
    const TxPowerStep step = apply_tx_power(c.requested);
    EXPECT_EQ(step.dbm, c.applied) << "requested " << c.requested;
    EXPECT_EQ(step.reg, c.reg) << "requested " << c.requested;
  }
}

TEST(Nrf52840Model, TxPowerNeverExceedsTheRequestWithinTheRange) {
  for (int requested = -40; requested <= 8; requested++)
    EXPECT_LE(apply_tx_power(requested).dbm, requested);
}

TEST(Nrf52840Model, TxPowerRegisterIsTheS8OfTheDbmValue) {
  for (int requested = -40; requested <= 8; requested++) {
    const TxPowerStep step = apply_tx_power(requested);
    EXPECT_EQ(step.reg, static_cast<uint8_t>(step.dbm));
  }
}

TEST(Nrf52840Model, FrequencyRegisterCountsMhzAbove2400) {
  EXPECT_EQ(frequency_register(ieee::channel_centre_hz(11)), 5);
  EXPECT_EQ(frequency_register(ieee::channel_centre_hz(20)), 50);
  EXPECT_EQ(frequency_register(ieee::channel_centre_hz(26)), 80);
}

TEST(Nrf52840Model, EveryResetreasBitMapsToItsCause) {
  EXPECT_EQ(reset_cause_from_resetreas(0), bridle::ResetCause::POWER_ON);
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::RESETPIN), bridle::ResetCause::PIN);
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::DOG), bridle::ResetCause::WATCHDOG);
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::SREQ), bridle::ResetCause::SOFT);
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::LOCKUP), bridle::ResetCause::WATCHDOG);
}

TEST(Nrf52840Model, ResetreasBitsThatAreNotResetsReportPowerOn) {
  EXPECT_EQ(reset_cause_from_resetreas(1u << 16), bridle::ResetCause::POWER_ON);  // wake from System OFF
}

TEST(Nrf52840Model, ResetreasPrioritisesWatchdogThenSoftThenPin) {
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::DOG | resetreas::SREQ | resetreas::RESETPIN),
            bridle::ResetCause::WATCHDOG);
  EXPECT_EQ(reset_cause_from_resetreas(resetreas::SREQ | resetreas::RESETPIN), bridle::ResetCause::SOFT);
}

TEST(Nrf52840Model, PlanTxKeepsAStartThatLeavesTimeToRamp) {
  const TxPlan plan = plan_tx(10000, 9000);
  EXPECT_EQ(plan.txen_us, 10000 - RAMP_UP_US);
  EXPECT_EQ(plan.start_us, 10000u);
}

TEST(Nrf52840Model, PlanTxAcceptsTheEarliestStartTheCoreAllows) {
  // The core keeps a start tx_lead_us() (ramp-up plus 20 µs) after the clock; the margin is below that.
  const uint32_t now = 5000;
  const TxPlan plan = plan_tx(now + radio_info().tx_lead_us(), now);
  EXPECT_EQ(plan.start_us, now + radio_info().tx_lead_us());
  EXPECT_GE(plan.txen_us - now, MIN_ARM_US);
}

TEST(Nrf52840Model, PlanTxMovesALateStartToTheEarliestPossible) {
  const TxPlan plan = plan_tx(5010, 5000);  // 10 µs ahead: the 40 µs ramp-up does not fit
  EXPECT_EQ(plan.txen_us, 5000 + MIN_ARM_US);
  EXPECT_EQ(plan.start_us, 5000 + MIN_ARM_US + RAMP_UP_US);
}

TEST(Nrf52840Model, PlanTxIsWrapSafe) {
  const uint32_t now = 0xFFFFFF00u;
  const TxPlan plan = plan_tx(now + 500, now);  // the start is after the wrap
  EXPECT_EQ(plan.txen_us, now + 500 - RAMP_UP_US);
  EXPECT_EQ(plan.start_us, now + 500);
  const TxPlan late = plan_tx(0xFFFFFF10u, now + 0x20);  // the start is already past, across the wrap
  EXPECT_EQ(late.txen_us, now + 0x20 + MIN_ARM_US);
}

TEST(Nrf52840Model, PlanCcaPutsTheStartWhereAskedWhenThereIsLead) {
  const CcaPlan plan = plan_cca(20000, 10000);
  EXPECT_EQ(plan.start_us, 20000u);
  EXPECT_EQ(plan.start_us - plan.rxen_us, CCA_LEAD_US);
  // The order of the chain: receiver, ready, settle, sample, decision, ramp-up, on air.
  EXPECT_EQ(plan.ed_us, plan.rxen_us + RAMP_UP_US + ED_SETTLE_US);
  EXPECT_EQ(plan.txen_us, plan.ed_us + ED_WINDOW_US + CCA_DECISION_US);
  EXPECT_EQ(plan.start_us, plan.txen_us + RAMP_UP_US);
}

TEST(Nrf52840Model, PlanCcaMovesAStartThatLeavesNoRoomForTheCheck) {
  const uint32_t now = 10000;
  const CcaPlan plan = plan_cca(now + radio_info().tx_lead_us(), now);  // the earliest start without a check
  EXPECT_EQ(plan.rxen_us, now + MIN_ARM_US + RADIO_DISABLE_US);         // time to switch off what the radio is doing
  EXPECT_EQ(plan.start_us, now + MIN_ARM_US + RADIO_DISABLE_US + CCA_LEAD_US);
  EXPECT_GT(plan.start_us, now + radio_info().tx_lead_us());
  EXPECT_LE(plan.start_us - now, 1000u);  // spec §5: the start latency bound, check included
}

TEST(Nrf52840Model, TheEnergyDetectIsSixPeriodsAndFitsTheStartBound) {
  EXPECT_EQ(ED_WINDOW_US, 768u);
  EXPECT_EQ(CCA_LEAD_US, 918u);
  EXPECT_LE(CCA_LEAD_US, bridle::profile_ieee802154_oqpsk_250k::TX_START_CCA_US);
  // Longer than the gap between two 352 us frames of a 1000 us train, so every phase overlaps a frame.
  EXPECT_GT(ED_WINDOW_US, 1000u - 352u);
}

TEST(Nrf52840Model, PlanCcaPutsTheDetectBetweenRampUpAndTheDecision) {
  const CcaPlan plan = plan_cca(20000, 10000);
  EXPECT_EQ(plan.ed_us - plan.rxen_us, RAMP_UP_US + ED_SETTLE_US);
  EXPECT_EQ(plan.txen_us - plan.ed_us, ED_WINDOW_US + CCA_DECISION_US);
  EXPECT_EQ(plan.start_us - plan.rxen_us, 918u);
}

TEST(Nrf52840Model, EnergyDetectLevelIsOneDbPerCountAboveTheOffset) {
  EXPECT_EQ(ed_dbm(0), -92);
  EXPECT_EQ(ed_dbm(17), -75);  // the 2.4 GHz host's default threshold
  EXPECT_EQ(ed_dbm(22), -70);
  EXPECT_EQ(ed_dbm(219), 127);   // -92 + 219 = 127, the int8_t maximum
  EXPECT_EQ(ed_dbm(0xFF), 127);  // saturates
}

TEST(Nrf52840Model, RssiRegisterHoldsTheNegativeDbm) {
  EXPECT_EQ(rssi_dbm(0), 0);
  EXPECT_EQ(rssi_dbm(63), -63);
  EXPECT_EQ(rssi_dbm(127), -127);
  EXPECT_EQ(rssi_dbm(0xFF), -127);  // only the 7 bits of the field count
}

TEST(Nrf52840Model, ReconstructedFcsOfAGoodFrameIsTheCrcOfItsPayload) {
  // The spec's example frame: payload 01696f0a00fedcba123456000103, FCS dfe3 (low byte first) by CRC-16/KERMIT.
  const uint8_t payload[] = {0x01, 0x69, 0x6F, 0x0A, 0x00, 0xFE, 0xDC, 0xBA, 0x12, 0x34, 0x56, 0x00, 0x01, 0x03};
  EXPECT_EQ(reconstruct_fcs(payload, sizeof(payload), true), 0xE3DF);
}

TEST(Nrf52840Model, ReconstructedFcsOfABadFrameIsNeverTheCorrectOne) {
  const uint8_t payload[] = {1, 2, 3};
  const uint16_t good = reconstruct_fcs(payload, sizeof(payload), true);
  EXPECT_EQ(reconstruct_fcs(payload, sizeof(payload), false), static_cast<uint16_t>(~good));
  EXPECT_NE(reconstruct_fcs(payload, sizeof(payload), false), good);
}

TEST(Nrf52840Model, LqiIsTheStoredByteTimesFourSaturating) {
  EXPECT_EQ(lqi_from_register(0, 16), 0);
  EXPECT_EQ(lqi_from_register(15, 16), 60);
  EXPECT_EQ(lqi_from_register(63, 16), 252);
  EXPECT_EQ(lqi_from_register(64, 16), 255);
  EXPECT_EQ(lqi_from_register(255, 16), 255);
}

TEST(Nrf52840Model, LqiOfAFrameShorterThanThreeOctetsIsZero) {
  EXPECT_EQ(lqi_from_register(40, 2), 0);  // FCS only: the radio's value is not valid
  EXPECT_EQ(lqi_from_register(40, 3), 160);
}

}  // namespace
