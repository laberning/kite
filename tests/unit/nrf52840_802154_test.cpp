/// @file nrf52840_802154_test.cpp
/// @brief The nRF52840 model: descriptor, TX power rounding at every step boundary, register values
/// for channels 11/20/26, and every RESETREAS bit.
/// @ingroup kite_tests

#include "models/nrf52840_802154.h"

#include "core/bounded_wait.h"
#include "core/profile_802154.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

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
  EXPECT_EQ(info.max_payload_bytes, 125);
  EXPECT_EQ(info.ramp_up_us, RAMP_UP_US);
  EXPECT_EQ(info.strobe_jitter_us, STROBE_JITTER_US);
  EXPECT_LE(info.strobe_jitter_us, 50);  // spec §11 Q4 bound
  EXPECT_EQ(info.strobe_min_gap_us, STROBE_MIN_GAP_US);
  EXPECT_GE(info.strobe_min_gap_us, info.ramp_up_us + kite::hal::TX_ARM_MARGIN_US)
      << "a slot is armed after the ramp-up and the core's arming margin";
}

TEST(Nrf52840Model, DescriptorCarriesTheCapsHomeIoControlRequires) {
  // spec §4 "What Home IO Control requires" for io-homecontrol 2.4 GHz.
  const uint32_t required = bridle::radio_caps::STROBE | bridle::radio_caps::RX_SCAN;
  const uint32_t caps = radio_info().caps;
  EXPECT_EQ(caps & required, required);
  EXPECT_NE(caps & bridle::radio_caps::CCA, 0u);
  EXPECT_EQ(radio_info().max_preamble_bytes, 0) << "the preamble of an 802.15.4 frame is fixed";
  const uint32_t defined =
      bridle::radio_caps::STROBE | bridle::radio_caps::AT_TIME | bridle::radio_caps::RX_SCAN | bridle::radio_caps::CCA;
  EXPECT_EQ(caps & ~defined, 0u) << "a retired capability bit is sent as 0 (spec §4)";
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
  EXPECT_EQ(CHIP, bridle::Chip::NRF52840);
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
  EXPECT_LE(CCA_LEAD_US, bridle::profile_ieee802154_oqpsk_250k::TX_CCA_LATENCY_US);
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

// === The wait of a `get_rssi` for the receiver, across the clock wrap ===

TEST(Nrf52840Model, TheWaitForTheReceiverEndsWhenItListensAlsoAcrossTheClockWrap) {
  uint32_t clock = 0xFFFFFFF0U;  // 16 µs before the wrap; each look at the clock is 1 µs later
  const auto now = [&clock] { return clock++; };
  int looks = 0;
  const auto listening = [&looks] { return ++looks > 40; };  // the receiver is up 40 looks, so past the wrap
  EXPECT_TRUE(kite::core::wait_for(listening, RSSI_READY_WAIT_US, now));
}

TEST(Nrf52840Model, TheWaitForTheReceiverGivesUpAfterItsLimitAlsoAcrossTheClockWrap) {
  const uint32_t started = 0xFFFFFFF0U;
  uint32_t clock = started;
  const auto now = [&clock] { return clock++; };
  uint32_t looks = 0;
  const auto never = [&looks] {
    looks++;
    return false;
  };
  EXPECT_FALSE(kite::core::wait_for(never, RSSI_READY_WAIT_US, now));
  EXPECT_LT(looks, 3 * RSSI_READY_WAIT_US) << "a wait that straddles the wrap ends at its limit, not half a wrap later";
  EXPECT_GE(clock - started, RSSI_READY_WAIT_US) << "and not before it: the wrap does not cut the wait short";
}

// === When a `get_rssi` may be sampled (rssi_step) ===

/// What walk_reading() ended with: the look (µs after the ask) at which the step said SAMPLE or FAULT, or none.
struct Walk {
  bool sampled{false};
  bool faulted{false};
  uint32_t at_us{0};
};

/// Steps a reading asked at @p asked_us as the port does, one look per µs of the clock (which wraps with
/// @p asked_us), with the receiver in a receiving state from @p listening_after_us on.
Walk walk_reading(uint32_t asked_us, uint32_t listening_after_us, uint32_t looks) {
  Walk walk;
  for (uint32_t n = 0; n < looks; n++) {
    const RssiStep step = rssi_step(asked_us, asked_us + n, n >= listening_after_us);
    if (step != RssiStep::WAIT) {
      walk.sampled = step == RssiStep::SAMPLE;
      walk.faulted = step == RssiStep::FAULT;
      walk.at_us = n;
      break;
    }
  }
  return walk;
}

TEST(Nrf52840Rssi, TheSampleIsTakenNoEarlierThanTheSettleAfterTheReceiverWasAskedToListen) {
  // The stamp is the retune's or the end of a transmission's: the receiver is in an Rx state after RSSI_LISTEN_US and
  // the sample waits out the settle on top.
  const Walk walk = walk_reading(5000, RSSI_LISTEN_US, 10 * (RSSI_LISTEN_US + RSSI_SETTLE_US));
  EXPECT_TRUE(walk.sampled);
  EXPECT_EQ(walk.at_us, RSSI_LISTEN_US + RSSI_SETTLE_US);
}

TEST(Nrf52840Rssi, NoSampleIsTakenBeforeTheSettleHoweverEarlyTheStateReadsAsListening) {
  // The state register still reads Rx for a moment after a retune is requested (the old receiver). The settle holds.
  for (uint32_t elapsed = 0; elapsed < RSSI_LISTEN_US + RSSI_SETTLE_US; elapsed++)
    EXPECT_EQ(rssi_step(7000, 7000 + elapsed, true), RssiStep::WAIT) << elapsed;
  EXPECT_EQ(rssi_step(7000, 7000 + RSSI_LISTEN_US + RSSI_SETTLE_US, true), RssiStep::SAMPLE);
}

TEST(Nrf52840Rssi, AChannelListenedOnForLongIsSampledAtOnce) {
  EXPECT_EQ(rssi_step(1000, 1000 + 500000, true), RssiStep::SAMPLE) << "500 ms of listening needs no further wait";
}

TEST(Nrf52840Rssi, TheSettleIsRightAcrossTheWrapOfTheClock) {
  const uint32_t asked = 0xFFFFFFF0U;  // 16 µs before the wrap
  const uint32_t due = RSSI_LISTEN_US + RSSI_SETTLE_US;
  EXPECT_EQ(rssi_step(asked, asked + due - 1, true), RssiStep::WAIT);
  EXPECT_EQ(rssi_step(asked, asked + due, true), RssiStep::SAMPLE);
  const Walk walk = walk_reading(asked, RSSI_LISTEN_US, 2 * due);
  EXPECT_TRUE(walk.sampled);
  EXPECT_EQ(walk.at_us, due) << "a look that straddles the wrap neither cuts the settle short nor doubles it";
}

TEST(Nrf52840Rssi, AReceiverThatNeverListensIsAFaultNotASample) {
  EXPECT_EQ(rssi_step(100, 100 + RSSI_READY_WAIT_US - 1, false), RssiStep::WAIT);
  EXPECT_EQ(rssi_step(100, 100 + RSSI_READY_WAIT_US, false), RssiStep::FAULT);
  EXPECT_EQ(rssi_step(100, 100 + RSSI_LISTEN_US + RSSI_SETTLE_US + 5000, false), RssiStep::FAULT)
      << "after the settle a radio that is not receiving is never sampled";
  const Walk walk = walk_reading(0xFFFFFFF0U, 1U << 30, 3 * RSSI_READY_WAIT_US);
  EXPECT_TRUE(walk.faulted);
  EXPECT_EQ(walk.at_us, RSSI_READY_WAIT_US) << "also across the wrap";
}

TEST(Nrf52840Rssi, TheAdvertisedReadingTimeCoversTheListenTheSettleAndTheSample) {
  EXPECT_EQ(radio_info().rssi_ready_us, RSSI_READING_MAX_US);
  EXPECT_GE(RSSI_READING_MAX_US, RSSI_LISTEN_US + RSSI_SETTLE_US + MIN_ARM_US);
  EXPECT_GE(RSSI_READY_WAIT_US, RSSI_LISTEN_US) << "the fault waits for the ramp-up the model counts on";
}

TEST(Nrf52840Rssi, TheMeasuringSpinIsOffAndItsCapOutlastsAReadingAfterARetune) {
  // Neither the plain nor the probe host build defines KITE_NRF_RSSI_SPIN; only a measuring firmware build does.
  EXPECT_FALSE(RSSI_SPIN);
  EXPECT_GT(RSSI_SPIN_CAP_US, RSSI_READY_WAIT_US + RSSI_SETTLE_US) << "the spin ends on the sample or the fault";
}

// === Which receive events the handler takes first (rx_plan) ===

TEST(Nrf52840RxPlan, NothingPendingDoesNothing) {
  for (bool active : {false, true}) {
    const RxPlan plan = rx_plan(active, false, false);
    EXPECT_EQ(plan.first, RxStep::NONE);
    EXPECT_EQ(plan.second, RxStep::NONE);
  }
}

TEST(Nrf52840RxPlan, AFrameStartAloneStartsTheFrame) {
  const RxPlan plan = rx_plan(false, true, false);
  EXPECT_EQ(plan.first, RxStep::START);
  EXPECT_EQ(plan.second, RxStep::NONE);
}

TEST(Nrf52840RxPlan, AnEndAloneDeliversTheOpenFrame) {
  const RxPlan plan = rx_plan(true, false, true);
  EXPECT_EQ(plan.first, RxStep::DELIVER);
  EXPECT_EQ(plan.second, RxStep::NONE);
}

TEST(Nrf52840RxPlan, AnEndWithNoOpenFrameIsCountedLostNotLeftForTheCoreToDropSilently) {
  const RxPlan plan = rx_plan(false, false, true);
  EXPECT_EQ(plan.first, RxStep::LOST);
  EXPECT_EQ(plan.second, RxStep::NONE);
}

TEST(Nrf52840RxPlan, TheStartAndTheEndOfOneFrameFoundTogetherAreTakenInThatOrder) {
  // The handler was late for a whole short frame: its FRAMESTART and its END are both set and no frame is open.
  const RxPlan plan = rx_plan(false, true, true);
  EXPECT_EQ(plan.first, RxStep::START);
  EXPECT_EQ(plan.second, RxStep::DELIVER);
}

TEST(Nrf52840RxPlan, TheEndOfTheOpenFrameAndTheStartOfTheNextAreNotDeliveredFromAnOverwrittenBuffer) {
  // The next frame's PHR is in the buffer already: the open frame is lost, and the next one is not.
  const RxPlan plan = rx_plan(true, true, true);
  EXPECT_EQ(plan.first, RxStep::LOST);
  EXPECT_EQ(plan.second, RxStep::START) << "the next frame's start is not ignored";
}

TEST(Nrf52840RxPlan, AStartWhileAFrameIsOpenCountsTheOpenOneLostAndStartsTheNew) {
  const RxPlan plan = rx_plan(true, true, false);
  EXPECT_EQ(plan.first, RxStep::LOST);
  EXPECT_EQ(plan.second, RxStep::START);
}

TEST(Nrf52840RxPlan, EitherEventOfTheNextFrameMarksTheBufferOverwritten) {
  EXPECT_FALSE(rx_frame_overwritten(5000, 5000, false, 5352));
  EXPECT_TRUE(rx_frame_overwritten(5000, 6000, false, 5352)) << "the SFD of the next frame, 32 us before its PHR";
  EXPECT_TRUE(rx_frame_overwritten(5000, 5000, true, 5352)) << "its PHR";
}

TEST(Nrf52840RxPlan, AStampTakenAfterTheNextSfdIsCaughtByAnEndOlderThanTheStamp) {
  EXPECT_TRUE(rx_frame_overwritten(5000, 5000, false, 4700))
      << "the END delivered came before the stamp: it is an earlier frame's";
  EXPECT_FALSE(rx_frame_overwritten(5000, 5000, false, 5352)) << "the frame's own END";
  EXPECT_TRUE(rx_frame_overwritten(0xFFFFFF00U, 0xFFFFFF00U, false, 0xFFFFFE00U)) << "across the clock wrap";
  EXPECT_FALSE(rx_frame_overwritten(0xFFFFFF00U, 0xFFFFFF00U, false, 0x00000100U)) << "across the clock wrap";
}

TEST(Nrf52840RxPlan, ALostFrameCarriesItsOwnSfdTimeNotTheTimeTheHandlerFoundItLost) {
  EXPECT_EQ(lost_frame_t_us(true, 5000, 6000), 5000U) << "an open frame: the stamp taken at its start";
  EXPECT_EQ(lost_frame_t_us(false, 5000, 6000), 6000U) << "no start reported: the stamp the clock holds now";
}

// === A train of frames against a late handler ===

/// The core's side of a reception, as `core::Radio` keeps it: a start opens a frame unless one is open, an end
/// delivers it only while one is open (otherwise the core drops it silently), a loss counts it.
struct ModelCore {
  bool receiving{false};
  uint32_t delivered{0};
  uint32_t counted{0};
  uint32_t silent{0};
};

/// The result of running a train past a handler that runs @c hold_off_us after the first event it must serve.
struct TrainResult {
  ModelCore core;
  uint32_t overwritten_deliveries{0};  ///< Frames delivered with the next frame's bytes, stamp or signal level.
  uint32_t times_backwards{0};         ///< Reports to the core whose `t_us` is earlier than the report before.
};

/// Every frame's events wait for the handler (the hold-off of run_train() applies to all of them).
constexpr uint32_t ALL_FRAMES = UINT32_MAX;

/// Where the last bit's `PHYEND` falls against `END` on receive, in µs: up to a symbol (16 µs) before it, with it, up
/// to a symbol after it. The order is not measured; the train is run with each, and the rule of rx_frame_overwritten()
/// reads `END` alone, so every one gives the same accounting. `PHYEND` still enters the run as an interrupt source.
constexpr int32_t PHYEND_OFFSETS_US[] = {-16, -8, 0, 8, 16};

/// Runs @p frames frames of the strobe of spec vector `tx_io2g4_wake_strobe` (a 5-byte PSDU every 1000 µs; the PHR
/// reaches RAM 192 µs after a frame starts, the frame ends 352 µs after, its last bit @p phy_end_offset_us after
/// that) past the RADIO handler, held off: it enters @p start_hold_off_us after a `FRAMESTART` that waits for it,
/// @p end_hold_off_us after an `END` or `PHYEND` (the oldest event that waits decides), and takes 20 µs. Events are
/// flags, as in the hardware; the handler reads them, and the `END` capture after its flag, as it enters, takes the
/// steps of rx_plan() and checks rx_frame_overwritten() before it delivers. The hold-off applies only to the events of
/// frame @p held_frame (a single late handler), or to all frames for ALL_FRAMES (a handler late every time). What it
/// delivers is judged against the frame the `END` stands for: its bytes, its stamp and its signal level must be that
/// frame's.
TrainResult run_train(uint32_t frames, uint32_t start_hold_off_us, uint32_t end_hold_off_us,
                      uint32_t held_frame = ALL_FRAMES, int32_t phy_end_offset_us = 0) {
  constexpr uint32_t PERIOD_US = 1000;
  constexpr uint32_t SFD_US = 160;                        // ADDRESS: the SFD ends 160 µs after the frame starts
  constexpr uint32_t PHR_US = 192;                        // FRAMESTART: the PHR is in RAM
  constexpr uint32_t END_US = 352;                        // END: (4+1+1+5) bytes of 32 µs
  const uint32_t PHYEND_US = END_US + phy_end_offset_us;  // PHYEND: the last bit on the air
  constexpr uint32_t HANDLER_RUN_US = 20;
  struct Event {
    uint32_t t_us;
    enum { ADDRESS, FRAMESTART, END, PHYEND } kind;
    uint32_t frame;
  };
  std::vector<Event> events;
  for (uint32_t i = 0; i < frames; i++) {
    events.push_back({i * PERIOD_US + SFD_US, Event::ADDRESS, i});
    events.push_back({i * PERIOD_US + PHR_US, Event::FRAMESTART, i});
    events.push_back({i * PERIOD_US + END_US, Event::END, i});
    events.push_back({i * PERIOD_US + PHYEND_US, Event::PHYEND, i});
  }
  std::sort(events.begin(), events.end(), [](const Event &a, const Event &b) { return a.t_us < b.t_us; });

  TrainResult result;
  uint32_t sync_capture_us = 0;  // the clock as the last SFD stamped it
  uint32_t stamp_us = 0;         // the stamp the handler took at the frame's start
  bool framestart = false;
  bool end = false;
  bool phyend = false;          // an interrupt source only: the rule never reads it
  uint32_t end_capture_us = 0;  // the clock as the last END stamped it (the port's PPI capture)
  uint32_t buffer_frame = 0;    // whose PHR the buffer holds
  uint32_t sync_frame = 0;      // whose SFD the clock holds
  uint32_t stamp_frame = 0;     // whose SFD the handler's stamp is
  uint32_t ended_frame = 0;     // the frame the END flag stands for (the last one that ended)
  bool frame_active = false;
  uint32_t first_pending_us = 0;  // when the oldest unserved flag was set
  bool first_pending_is_end = false;
  uint32_t first_pending_frame = 0;
  bool any_pending = false;
  uint32_t busy_until_us = 0;
  size_t next = 0;
  uint32_t last_reported_us = 0;  // the t_us of the last report to the core
  auto report_at = [&](uint32_t t_us) {
    if (t_us < last_reported_us)
      result.times_backwards++;
    last_reported_us = t_us;
  };

  auto set_flags_until = [&](uint32_t t_us) {
    while (next < events.size() && events[next].t_us <= t_us) {
      const Event &e = events[next++];
      if (e.kind != Event::ADDRESS && !any_pending) {  // ADDRESS raises no interrupt: its flag only waits to be read
        any_pending = true;
        first_pending_us = e.t_us;
        first_pending_is_end = e.kind != Event::FRAMESTART;
        first_pending_frame = e.frame;
      }
      if (e.kind == Event::ADDRESS) {
        sync_capture_us = e.t_us;
        sync_frame = e.frame;
      }
      if (e.kind == Event::PHYEND)
        phyend = true;
      if (e.kind == Event::FRAMESTART) {
        framestart = true;
        buffer_frame = e.frame;
      }
      if (e.kind == Event::END) {
        end = true;
        end_capture_us = e.t_us;
        ended_frame = e.frame;
      }
    }
  };
  while (next < events.size() || any_pending) {
    if (!any_pending) {
      set_flags_until(events[next].t_us);
      continue;
    }
    const bool held = held_frame == ALL_FRAMES || first_pending_frame == held_frame;
    const uint32_t hold_off_us = !held ? 0 : first_pending_is_end ? end_hold_off_us : start_hold_off_us;
    const uint32_t run_at_us = std::max(first_pending_us + hold_off_us, busy_until_us);
    set_flags_until(run_at_us);  // everything that happened until the handler entered
    const bool saw_start = framestart;
    const bool saw_end = end;
    framestart = false;
    end = false;
    phyend = false;
    any_pending = false;
    const RxPlan plan = rx_plan(frame_active, saw_start, saw_end);
    for (const RxStep step : {plan.first, plan.second}) {
      if (step == RxStep::START) {
        stamp_us = sync_capture_us;
        stamp_frame = sync_frame;
        report_at(stamp_us);
        result.core.receiving = true;
        frame_active = true;
      } else if (step == RxStep::DELIVER) {
        // The check is the model's alone: the frame numbers are the test's own eyes on what the handler cannot see.
        const bool judged_lost = rx_frame_overwritten(stamp_us, sync_capture_us, framestart, end_capture_us);
        if (judged_lost) {
          report_at(lost_frame_t_us(true, stamp_us, sync_capture_us));
          if (result.core.receiving)
            result.core.counted++;
          result.core.receiving = false;
        } else if (result.core.receiving) {
          if (buffer_frame != ended_frame || stamp_frame != ended_frame)
            result.overwritten_deliveries++;  // the check missed an overwrite
          report_at(stamp_us);
          result.core.delivered++;
          result.core.receiving = false;
        } else {
          result.core.silent++;
        }
        frame_active = false;
      } else if (step == RxStep::LOST) {
        report_at(lost_frame_t_us(frame_active, stamp_us, sync_capture_us));
        result.core.counted++;
        result.core.receiving = false;
        frame_active = false;
      }
    }
    // Flags set while the handler ran stay for the next pass; set_flags_until() notes the first of them, with its own
    // time and frame, and the next pass enters no earlier than this one ends.
    busy_until_us = run_at_us + HANDLER_RUN_US;
    set_flags_until(busy_until_us);
    any_pending = framestart || end || phyend;
    if (!any_pending && next >= events.size())
      break;
  }
  // The core's end timer counts a frame that stayed open for good.
  if (result.core.receiving)
    result.core.counted++;
  return result;
}

/// Checks a train past a handler held off by @p start_hold_off_us at a `FRAMESTART` and @p end_hold_off_us at an `END`:
/// no frame vanishes (every one is delivered intact or counted), and, below @p clean_below_us, all are delivered.
/// Runs it with `PHYEND` at each of PHYEND_OFFSETS_US.
void expect_train_accounted(uint32_t start_hold_off_us, uint32_t end_hold_off_us, uint32_t clean_below_us) {
  for (const int32_t phy_end_offset_us : PHYEND_OFFSETS_US) {
    const TrainResult r = run_train(511, start_hold_off_us, end_hold_off_us, ALL_FRAMES, phy_end_offset_us);
    const std::string at = "start held " + std::to_string(start_hold_off_us) + " us, end held " +
                           std::to_string(end_hold_off_us) + " us, PHYEND at END " + std::to_string(phy_end_offset_us) +
                           " us";
    EXPECT_EQ(r.core.silent, 0U) << at << ": an end reached the core with no frame open, and was dropped unseen";
    EXPECT_EQ(r.overwritten_deliveries, 0U) << at << ": a frame was delivered with the next frame's bytes";
    EXPECT_EQ(r.core.delivered + r.core.counted, 511U) << at << ": a frame was neither delivered nor counted";
    EXPECT_EQ(r.times_backwards, 0U) << at << ": an event carried an earlier t_us than the one before it";
    if (std::max(start_hold_off_us, end_hold_off_us) < clean_below_us) {
      EXPECT_EQ(r.core.delivered, 511U) << at;
    }
  }
}

/// From the end of a strobe frame to the SFD of the next: the period less the airtime, plus the 160 µs of preamble and
/// SFD. The SFD stamps the clock, 32 µs before the PHR reaches the buffer: from here the frame is counted lost.
constexpr uint32_t END_TO_NEXT_SFD_US = (1000 - 352) + 160;
/// From a frame's `FRAMESTART` to the next frame's SFD: a handler that serves the `FRAMESTART` from here takes the next
/// frame's stamp and signal level for its own. Nothing the handler reads tells the two apart except the `END`
/// capture, which is older than the stamp.
constexpr uint32_t START_TO_NEXT_SFD_US = 1000 + 160 - 192;
/// From a frame's `FRAMESTART` to the next frame's `END`: from here the handler finds the next frame whole, delivers it
/// with its own stamp and bytes, and the frame before it is gone without a count (the residue the port documents).
constexpr uint32_t START_TO_NEXT_END_US = 1000 + 352 - 192;

TEST(Nrf52840RxTrain, EveryFrameIsDeliveredWhileTheHandlerIsHeldOffForLessThanTheGapToTheNextFrame) {
  for (uint32_t hold_off_us = 0; hold_off_us < END_TO_NEXT_SFD_US; hold_off_us += 8)
    expect_train_accounted(0, hold_off_us, END_TO_NEXT_SFD_US);
}

TEST(Nrf52840RxTrain, ALateHandlerCountsTheFramesItCannotDeliverAndNeverLosesOneUnseen) {
  // The end of a frame held off past the next frame's start: the frame is counted lost and the next one is not ignored.
  for (uint32_t hold_off_us = 0; hold_off_us < START_TO_NEXT_SFD_US; hold_off_us += 7)
    expect_train_accounted(0, hold_off_us, END_TO_NEXT_SFD_US);
}

TEST(Nrf52840RxTrain, AHandlerHeldOffAtEveryEventAccountsForEveryFrameToo) {
  for (uint32_t hold_off_us = 0; hold_off_us < START_TO_NEXT_SFD_US; hold_off_us += 7)
    expect_train_accounted(hold_off_us, hold_off_us, END_TO_NEXT_SFD_US);
}

TEST(Nrf52840RxTrain, AFrameServedAfterTheNextSfdIsCountedLostNeverDeliveredWithTheNextFramesStampOrBytes) {
  // From the next frame's SFD until its END the handler finds the stamp and the buffer the next frame's. A frame
  // delivered then would carry the next frame's stamp and signal level, or its bytes under this frame's FCS verdict.
  for (const int32_t phy_end_offset_us : PHYEND_OFFSETS_US) {
    for (uint32_t hold_off_us = START_TO_NEXT_SFD_US - 40; hold_off_us < START_TO_NEXT_END_US; hold_off_us += 3) {
      const TrainResult r = run_train(511, hold_off_us, hold_off_us, 200, phy_end_offset_us);
      const std::string at = "frame 200 held " + std::to_string(hold_off_us) + " us, PHYEND at END " +
                             std::to_string(phy_end_offset_us) + " us";
      EXPECT_EQ(r.overwritten_deliveries, 0U) << at << ": a frame was delivered with the next frame's data";
      EXPECT_EQ(r.times_backwards, 0U) << at << ": an event carried an earlier t_us than the one before it";
      EXPECT_EQ(r.core.silent, 0U) << at;
      EXPECT_EQ(r.core.delivered + r.core.counted, 511U) << at << ": a frame was neither delivered nor counted";
    }
  }
}

TEST(Nrf52840RxTrain, AHandlerHeldOffForTheWholePeriodStillDeliversNothingWithTheWrongData) {
  // From the next frame's END the handler finds that frame whole and delivers it intact; the frame before is gone, and
  // the port documents that residue. What it must not do is deliver anything with the wrong stamp, bytes or level.
  for (uint32_t hold_off_us = START_TO_NEXT_END_US; hold_off_us < 3 * START_TO_NEXT_END_US; hold_off_us += 11) {
    for (const int32_t phy_end_offset_us : PHYEND_OFFSETS_US) {
      const TrainResult r = run_train(511, hold_off_us, hold_off_us, ALL_FRAMES, phy_end_offset_us);
      EXPECT_EQ(r.overwritten_deliveries, 0U) << "held " << hold_off_us << " us, PHYEND at END " << phy_end_offset_us;
      EXPECT_EQ(r.times_backwards, 0U) << "held " << hold_off_us << " us, PHYEND at END " << phy_end_offset_us;
    }
  }
}

// === The register the END capture and the clear-channel check's compare share (EndCaptureGate) ===

/// The shared capture/compare register, the PPI channel of the END capture and the compare of the check, as the
/// hardware behaves, behind the interface the port gives EndCaptureGate. @c inject_before_op runs before every
/// hardware step of the gate's sequences, so a test can let an `END` fall between any two of them.
struct SharedRegisterHw {
  bool ppi_on{false};          ///< The PPI channel RADIO.END -> CAPTURE is on.
  bool check_chain_on{false};  ///< The PPI channel COMPARE -> RXEN of the check is on (the port's PPI_CCA_CHAIN).
  uint32_t reg{0};             ///< TIMER3.CC[RX_END], which is also CC[CCA_RXEN].
  bool compare_fired{false};   ///< TIMER3.EVENTS_COMPARE[CCA_RXEN].
  uint32_t rxen_us{0};         ///< When the compare started the receiver through the PPI; 0 when it did not.
  uint32_t now_us{0};          ///< The clock.
  int end_flags{0};            ///< RADIO.EVENTS_END has been set this often (the handler reads it as a flag).
  int step{0};                 ///< Hardware steps taken by the gate's sequences.
  int inject_at_step{-1};      ///< Let an END fall before this step; -1 for none.
  std::vector<std::string> ops;

  void before_op(const char *name) {
    ops.emplace_back(name);
    if (step++ == inject_at_step)
      end_event();
  }
  void end_capture_ppi(bool on) {
    before_op(on ? "ppi_on" : "ppi_off");
    ppi_on = on;
  }
  void settle() { before_op("settle"); }
  void write_register(uint32_t value_us) {
    before_op("write");
    reg = value_us;
  }
  bool compare_event_set() { return compare_fired; }

  /// A frame ends at the current time: the flag is set, and the capture happens if the channel is on.
  void end_event() {
    end_flags++;
    if (ppi_on)
      reg = now_us;
  }
  /// Moves the clock; the compare fires on equality with the register while the check's chain is on.
  void advance_to(uint32_t t_us) {
    now_us = t_us;
    if (reg == now_us) {
      compare_fired = true;
      if (check_chain_on)
        rxen_us = now_us;
    }
  }
};

TEST(Nrf52840EndCaptureGate, TheCaptureIsOffAndReadBackBeforeTheCompareIsWritten) {
  SharedRegisterHw hw;
  EndCaptureGate gate;
  gate.enable_capture(hw, 100);
  hw.ops.clear();
  gate.arm_compare(hw, 5000);
  EXPECT_EQ(hw.ops, (std::vector<std::string>{"ppi_off", "settle", "write"}));
  EXPECT_TRUE(gate.compare_armed());
  EXPECT_FALSE(gate.capture_on());
}

TEST(Nrf52840EndCaptureGate, TheMarkerIsWrittenBeforeTheCaptureIsSwitchedOn) {
  // In the other order an END between the two steps is captured and then overwritten by the marker: a good frame
  // counted lost. Marker first, a capture can only follow it.
  SharedRegisterHw hw;
  EndCaptureGate gate;
  ASSERT_TRUE(gate.enable_capture(hw, 100));
  EXPECT_EQ(hw.ops, (std::vector<std::string>{"write", "ppi_on"}));
  hw.now_us = 101;
  hw.end_event();
  EXPECT_TRUE(gate.capture_valid(hw.reg)) << "an END right after the switch-on is captured and trusted";
}

TEST(Nrf52840EndCaptureGate, AnEndBetweenAnyTwoStepsOfArmingNeverLeavesAnythingButTheCompareInTheRegister) {
  // The END can land before the channel is off (captured, then overwritten by the compare) or after it (not captured).
  for (int inject = 0; inject < 4; inject++) {
    SharedRegisterHw hw;
    EndCaptureGate gate;
    hw.now_us = 1000;
    gate.enable_capture(hw, 900);
    hw.step = 0;
    hw.inject_at_step = inject;
    gate.arm_compare(hw, 5000);
    hw.check_chain_on = true;
    EXPECT_EQ(hw.reg, 5000U) << "END before step " << inject;
    hw.advance_to(5000);
    EXPECT_EQ(hw.rxen_us, 5000U) << "the compare fires exactly when planned, END before step " << inject;
  }
}

TEST(Nrf52840EndCaptureGate, AnEndWhileTheCompareIsArmedNeitherMovesItNorProducesACaptureTheGuardReads) {
  SharedRegisterHw hw;
  EndCaptureGate gate;
  hw.now_us = 1000;
  gate.enable_capture(hw, 900);
  gate.arm_compare(hw, 5000);
  hw.check_chain_on = true;
  for (uint32_t t_us : {1200U, 2500U, 4999U}) {
    hw.advance_to(t_us);
    hw.end_event();
    EXPECT_EQ(hw.reg, 5000U) << "an END at " << t_us << " us must not write the compare's register";
    EXPECT_FALSE(gate.capture_valid(hw.reg)) << "and what the register holds is not an END capture";
  }
  hw.advance_to(5000);
  EXPECT_EQ(hw.rxen_us, 5000U);
}

TEST(Nrf52840EndCaptureGate, ACaptureIsRefusedWhileTheCompareIsArmedAndGivenBackOnlyOnceItHasFiredOrWasCancelled) {
  SharedRegisterHw hw;
  EndCaptureGate gate;
  gate.arm_compare(hw, 5000);
  hw.check_chain_on = true;
  hw.ops.clear();
  EXPECT_FALSE(gate.enable_capture(hw, 2000)) << "the compare is pending";
  EXPECT_TRUE(hw.ops.empty()) << "a refusal touches neither the register nor the channel";
  EXPECT_FALSE(hw.ppi_on);
  hw.advance_to(3000);
  gate.compare_done(hw);
  EXPECT_TRUE(gate.compare_armed()) << "the compare event is not set: the compare has not fired";
  EXPECT_FALSE(gate.enable_capture(hw, 3000));
  hw.advance_to(5000);
  hw.check_chain_on = false;  // the port clears the chain, then asks the gate
  gate.compare_done(hw);
  EXPECT_FALSE(gate.compare_armed());
  EXPECT_TRUE(gate.enable_capture(hw, 5100));
  EXPECT_TRUE(hw.ppi_on);

  SharedRegisterHw other;
  EndCaptureGate cancelled;
  cancelled.arm_compare(other, 9000);
  EXPECT_FALSE(cancelled.enable_capture(other, 10));
  cancelled.cancel_compare();
  EXPECT_TRUE(cancelled.enable_capture(other, 20));
  EXPECT_EQ(other.reg, 20U) << "the marker replaces the cancelled compare value";
}

TEST(Nrf52840EndCaptureGate, AnEndThatFellInTheWindowWithTheCaptureOffIsCountedNotDeliveredOnAStaleRegister) {
  // A frame opened at 100 µs ends at 450 µs while the capture is off; the register still holds a check's compare
  // value at 9000 µs, which is later than the stamp, so rx_frame_overwritten() alone would call the frame intact.
  SharedRegisterHw hw;
  EndCaptureGate gate;
  gate.arm_compare(hw, 9000);
  hw.check_chain_on = true;
  hw.now_us = 450;
  hw.end_event();
  EXPECT_FALSE(rx_frame_overwritten(100, 100, false, hw.reg)) << "the stale value would pass the frame guard";
  EXPECT_FALSE(gate.capture_valid(hw.reg)) << "the gate says the register is not this END's capture";
  // The same for an END that falls between the channel being cancelled and enabled again.
  gate.cancel_compare();
  gate.disable_capture(hw);
  hw.now_us = 600;
  hw.end_event();
  EXPECT_FALSE(gate.capture_valid(hw.reg));
}

TEST(Nrf52840EndCaptureGate, AnEndFlagWithNoCaptureSinceTheChannelWasEnabledIsNotTrusted) {
  SharedRegisterHw hw;
  EndCaptureGate gate;
  hw.now_us = 700;
  ASSERT_TRUE(gate.enable_capture(hw, 700));
  hw.end_flags = 1;  // a flag set by an END that the channel did not capture (it fell before the enable)
  EXPECT_FALSE(gate.capture_valid(hw.reg)) << "the register still holds the marker";
  hw.now_us = 1052;
  hw.end_event();
  EXPECT_TRUE(gate.capture_valid(hw.reg)) << "an END after the enable is captured and read";
  EXPECT_EQ(hw.reg, 1052U);
}

TEST(Nrf52840EndCaptureGate, ACaptureReadAfterTheChannelWasSwitchedOffIsNotTrusted) {
  SharedRegisterHw hw;
  EndCaptureGate gate;
  hw.now_us = 100;
  gate.enable_capture(hw, 50);
  hw.end_event();
  ASSERT_TRUE(gate.capture_valid(hw.reg));
  gate.disable_capture(hw);
  EXPECT_FALSE(gate.capture_valid(hw.reg));
}

TEST(Nrf52840EndCaptureGate, TheCheckChainAndTheCaptureChannelAreNeverOnTogetherWhateverTheOrderOfEvents) {
  // The port's sequences in random order with ENDs and time between them. Invariants at every step: the check's chain
  // is on only while the gate holds the compare, the capture channel is off then, and the register holds the compare.
  uint32_t seed = 12345;
  const auto next = [&seed](uint32_t n) {
    seed = seed * 1664525U + 1013904223U;
    return (seed >> 16) % n;
  };
  SharedRegisterHw hw;
  EndCaptureGate gate;
  uint32_t compare_us = 0;
  bool armed = false;  // the check's chain is on
  for (int i = 0; i < 20000; i++) {
    hw.now_us += 1 + next(40);
    switch (next(6)) {
      case 0:  // transmit(cca): the check's chain off and cancelled, then arm (the gate itself switches the capture
               // off)
        hw.check_chain_on = false;
        gate.cancel_compare();
        compare_us = hw.now_us + 100 + next(500);
        gate.arm_compare(hw, compare_us);
        hw.compare_fired = false;
        hw.check_chain_on = armed = true;
        break;
      case 1:  // receive() or idle(): cancel_scheduled_(), then enable (receive)
        gate.disable_capture(hw);
        hw.check_chain_on = armed = false;
        gate.cancel_compare();
        if (next(2) == 0)
          gate.enable_capture(hw, hw.now_us);
        break;
      case 2:  // the energy detect ended: on_cca_sample_(), then arm_transmit_() with or without a receiver after
        if (armed && hw.compare_fired) {
          hw.check_chain_on = armed = false;
          gate.compare_done(hw);
          if (next(2) == 0)
            gate.enable_capture(hw, hw.now_us);
        }
        break;
      case 3:  // the time of the compare passes
        if (armed && kite::core::is_before(hw.now_us, compare_us))
          hw.advance_to(compare_us);
        break;
      default:  // a frame ends
        hw.end_event();
        break;
    }
    if (armed) {
      ASSERT_FALSE(hw.ppi_on) << "step " << i << ": the capture channel is on while the check's compare is armed";
      ASSERT_TRUE(gate.compare_armed()) << "step " << i;
      ASSERT_EQ(hw.reg, compare_us) << "step " << i << ": an END moved the compare";
    }
    if (hw.ppi_on) {
      ASSERT_FALSE(gate.compare_armed()) << "step " << i;
      ASSERT_TRUE(gate.capture_on()) << "step " << i;
    }
  }
}

// === A scheduled strobe through the gate ===

/// The port's sequences for a strobe of @p slots frames and its main frame (Radio802154::transmit(),
/// cancel_scheduled_(), arm_transmit_(), on_transmit_end_()), reduced to the calls they make on the gate, with the
/// number of hardware steps each frame's arming took. The radio listens first, as it does when a `tx` with `at_time`
/// arrives; the strobe's slots ask for no `then_rx`, the main frame does.
struct StrobeRun {
  size_t first_slot_steps{0};      ///< Hardware steps the first slot's arming took.
  size_t later_slot_steps_max{0};  ///< The most any later slot's arming took.
  size_t main_frame_arm_steps{0};  ///< Gate steps of the main frame's cancel step (the arming itself has none).
  bool first_end_after_main_captured{
      false};  ///< The `END` of a frame received after the main frame is read as a capture.
};

StrobeRun run_scheduled_strobe(SharedRegisterHw &hw, EndCaptureGate &gate, size_t slots, bool first_slot_with_check) {
  StrobeRun run;
  hw.now_us = 1000;
  gate.reset(hw);
  gate.enable_capture(hw, hw.now_us);  // receive(): the radio listens, the capture is on
  const auto arm_frame = [&](bool then_rx, bool check) {
    // transmit(): cancel_scheduled_() first, then the check's compare for a frame that asks for it. Nothing else of
    // the gate runs while a frame is armed.
    const size_t before = hw.ops.size();
    gate.disable_capture(hw);
    gate.cancel_compare();
    if (check) {
      gate.arm_compare(hw, hw.now_us + 400);
      hw.check_chain_on = true;
      hw.advance_to(hw.now_us + 400);
      hw.check_chain_on = false;
      gate.compare_done(hw);  // on_cca_sample_(): the compare has fired
    }
    (void) then_rx;  // not a gate step: the capture follows the frame (below)
    return hw.ops.size() - before;
  };
  for (size_t k = 0; k < slots; k++) {
    const size_t steps = arm_frame(false, k == 0 && first_slot_with_check);
    if (k == 0)
      run.first_slot_steps = steps;
    else
      run.later_slot_steps_max = std::max(run.later_slot_steps_max, steps);
    hw.now_us += 1340;  // the slot goes out; its END finds the capture off
    hw.end_event();
  }
  run.main_frame_arm_steps = arm_frame(true, false);
  // The main frame ends (`PHYEND` handler): the receiver follows, so the capture is switched on.
  hw.now_us += 1340;
  hw.end_event();
  gate.enable_capture(hw, hw.now_us);
  hw.now_us += 400;  // the receiver is on and a frame ends
  hw.end_event();
  run.first_end_after_main_captured = gate.capture_valid(hw.reg) && hw.reg == hw.now_us;
  return run;
}

TEST(Nrf52840StrobeThroughTheGate, ASlotAfterTheFirstTakesNoHardwareStepFromTheGate) {
  // Every slot of the carrier is armed at or within a few µs of its earliest start, with little more than the core's
  // 20 µs arming margin as its budget.
  // The gate adds nothing to that: the capture is already off after the first slot.
  SharedRegisterHw hw;
  EndCaptureGate gate;
  const StrobeRun run = run_scheduled_strobe(hw, gate, 433, false);
  EXPECT_EQ(run.first_slot_steps, 2U) << "the first slot switches the listening receiver's capture off and reads back";
  EXPECT_EQ(run.later_slot_steps_max, 0U);
}

TEST(Nrf52840StrobeThroughTheGate, TheMainFrameArmsWithNoGateStepAndTheCaptureFollowsItsEnd) {
  SharedRegisterHw hw;
  EndCaptureGate gate;
  const StrobeRun run = run_scheduled_strobe(hw, gate, 433, false);
  EXPECT_EQ(run.main_frame_arm_steps, 0U);
  EXPECT_TRUE(run.first_end_after_main_captured);
}

TEST(Nrf52840StrobeThroughTheGate, AFirstFrameWithAClearChannelCheckStillGivesTheRegisterBackToTheCapture) {
  // The one frame that arms the compare: its steps are spent before the strobe (the check runs ahead of the first
  // slot), and the slots after it, and the main frame, take none.
  SharedRegisterHw hw;
  EndCaptureGate gate;
  const StrobeRun run = run_scheduled_strobe(hw, gate, 433, true);
  EXPECT_EQ(run.later_slot_steps_max, 0U);
  EXPECT_EQ(run.main_frame_arm_steps, 0U);
  EXPECT_TRUE(run.first_end_after_main_captured);
  EXPECT_FALSE(gate.compare_armed());
}

TEST(Nrf52840StrobeThroughTheGate, TheCaptureIsOffWhileEverySlotIsArmedAndTheRegisterKeepsNoCompare) {
  SharedRegisterHw hw;
  EndCaptureGate gate;
  run_scheduled_strobe(hw, gate, 8, true);
  // The run ends with the capture on after the main frame; a new `tx` switches it off again before it arms.
  gate.disable_capture(hw);
  gate.cancel_compare();
  EXPECT_FALSE(hw.ppi_on);
  EXPECT_FALSE(gate.capture_on());
}

// === The hardware count of a train's frames (TxTrainCount) ===

TEST(Nrf52840TxTrainCount, EveryFrameOfAStrobeCountedByTheRadioIsNoShortfall) {
  TxTrainCount train;
  uint32_t hw_total = 7;  // the counter has counted earlier trains
  train.begin(hw_total);
  for (uint32_t frame = 1; frame <= 511; frame++) {
    train.frame_armed();
    const uint32_t armed_at_end = train.armed();
    hw_total++;  // the radio's END of this frame
    train.frame_ended(hw_total, armed_at_end);
    EXPECT_EQ(train.shortfall_now(), 0U) << "frame " << frame;
  }
  EXPECT_EQ(train.armed(), 511U);
  EXPECT_EQ(train.hw_ends(), 511U);
  EXPECT_EQ(train.largest_shortfall(), 0U);
}

TEST(Nrf52840TxTrainCount, AFrameThatHadNoEndInTheRadioIsAShortfallAndTheLargestIsKeptAcrossTrains) {
  TxTrainCount train;
  uint32_t hw_total = 0;
  train.begin(hw_total);
  for (uint32_t frame = 1; frame <= 5; frame++) {
    train.frame_armed();
    if (frame != 3)
      hw_total++;  // frame 3's END never came
    train.frame_ended(hw_total, train.armed());
  }
  EXPECT_EQ(train.shortfall_now(), 1U);
  EXPECT_EQ(train.largest_shortfall(), 1U);
  EXPECT_EQ(train.armed(), 5U);
  EXPECT_EQ(train.hw_ends(), 4U);
  train.begin(hw_total);  // the next train: a clean one
  train.frame_armed();
  hw_total++;
  train.frame_ended(hw_total, train.armed());
  EXPECT_EQ(train.shortfall_now(), 0U);
  EXPECT_EQ(train.largest_shortfall(), 1U) << "the largest shortfall of any train stays";
}

TEST(Nrf52840TxTrainCount, ACounterThatWrapsMidTrainStillCountsTheTrainsEnds) {
  TxTrainCount train;
  uint32_t hw_total = 0xFFFFFFFEU;
  train.begin(hw_total);
  for (int frame = 0; frame < 4; frame++) {
    train.frame_armed();
    hw_total++;
    train.frame_ended(hw_total, train.armed());
  }
  EXPECT_EQ(train.hw_ends(), 4U);
  EXPECT_EQ(train.shortfall_now(), 0U);
}

}  // namespace
