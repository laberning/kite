#pragma once

/// @file sx1262_gfsk.h
/// @brief The SX1262 in GFSK packet mode as data and pure functions: what `ready` advertises, the
/// register encodings of the modem params, the packet-params block, the TX power range and the timing
/// constants of the chip. The port programs the chip with these values and the simulator reports the
/// same, so both describe one radio.
///
/// Sources are the Semtech SX1261/2 datasheet: "GFSK" modulation parameters (bit rate, pulse shape,
/// receiver bandwidth table, frequency deviation), `SetPacketParams` for GFSK (preamble length in
/// bits, preamble detector length, sync word length in bits, packet type, CRC type, whitening),
/// `SetRfFrequency`, `SetPaConfig` and `SetTxParams`, and the errata for the PA clamp and the GFSK
/// modulation quality. A constant the datasheet only bounds says so in its comment: it is either measured on
/// hardware (the figures are given with it) or a datasheet-level value that has not been.
/// @ingroup kite_models

#include "bridle_protocol.h"
#include "core/event_queue.h"
#include "hal/radio_hal.h"

#include <cstddef>
#include <cstdint>

namespace kite::models::sx1262 {

// === What the radio advertises (spec §4 `radio` info) ===

/// The crystal (TCXO) frequency every divider of the chip derives from, in Hz.
static constexpr uint32_t XTAL_HZ = 32000000;

/// The lowest frequency advertised, in Hz: the band the image calibration of the port covers
/// (863–870 MHz, datasheet "CalibrateImage" frequency bands) and the 868 MHz io-homecontrol channels
/// lie in.
static constexpr uint32_t BAND_MIN_HZ = 863000000;
/// The highest frequency advertised, in Hz.
static constexpr uint32_t BAND_MAX_HZ = 870000000;

/// The lowest TX power the chip sets, in dBm (datasheet `SetTxParams`: -9 to +22 dBm on the SX1262).
static constexpr int8_t TX_POWER_MIN_DBM = -9;
/// The highest TX power the chip sets, in dBm.
static constexpr int8_t TX_POWER_MAX_DBM = 22;

/// The longest frame the radio hands over: what one event-queue entry holds of an `rx_frame` (its fixed
/// body, `bridle::RX_FRAME_BODY_FIXED_BYTES`, and the payload). Smaller than the spec's 186, which a radio
/// with a bigger queue could offer (io needs 48).
static constexpr uint8_t MAX_PAYLOAD_BYTES =
    static_cast<uint8_t>(core::MAX_EVENT_BODY - bridle::RX_FRAME_BODY_FIXED_BYTES);

/// The longest preamble the chip sends, in bytes: `SetPacketParams` counts it in bits in 16 bits
/// (spec §5).
static constexpr uint16_t MAX_PREAMBLE_BYTES = 0xFFFF / 8;

/// The radio's descriptor: one `gfsk_raw` radio, 863–870 MHz, TX power -9..+22 dBm, preambles up to
/// 8191 bytes. Capabilities: `rx_scan` and `cca`; no `strobe` or `at_time` (the chip has no timed
/// transmission). Everything else a `gfsk_raw` radio does is the profile's (spec §4).
hal::RadioInfo radio_info();

// === Modem params (datasheet SetModulationParams, GFSK) ===

/// Bit times in a byte: the unit conversion between bytes and what `SetPacketParams` counts.
static constexpr unsigned BITS_PER_BYTE = 8;
/// Bytes of the parameters of `SetModulationParams` for GFSK: bit rate (3), pulse shape (1),
/// bandwidth (1), deviation (3).
static constexpr size_t MODULATION_PARAMS_BYTES = 8;
/// Bytes of the parameters of `SetPacketParams` for GFSK: preamble length (2), preamble detector (1),
/// sync word length (1), address filter (1), packet type (1), payload length (1), CRC type (1),
/// whitening (1).
static constexpr size_t PACKET_PARAMS_BYTES = 9;

/// The lowest bit rate the chip's modem supports, in bit/s.
static constexpr uint32_t BITRATE_MIN_BPS = 600;
/// The highest bit rate the chip's modem supports, in bit/s.
static constexpr uint32_t BITRATE_MAX_BPS = 300000;
/// The largest frequency deviation the chip's modem supports, in Hz.
static constexpr uint32_t FDEV_MAX_HZ = 200000;
/// The receiver bandwidth a radio uses until the host sets one, in Hz (the grid step the spec's
/// example names).
static constexpr uint32_t DEFAULT_RX_BW_HZ = 117300;

/// One step of the chip's receiver bandwidth grid.
struct BandwidthStep {
  uint32_t hz;  ///< The double-sided bandwidth, in Hz.
  uint8_t reg;  ///< The `Bandwidth` byte of `SetModulationParams`.
};

/// The step of the receiver bandwidth grid that is the nearest not below @p requested_hz
/// (spec §4 `rx_bw_hz`). @return false when @p requested_hz is above the widest step, which the
/// radio refuses with `out_of_range`.
bool rx_bandwidth_step(uint32_t requested_hz, BandwidthStep &out);

/// The `BitRate` register value for @p bitrate_bps: `32 · XTAL_HZ / bitrate_bps`, rounded to the
/// nearest (38 400 b/s → `0x00682B`).
uint32_t bitrate_register(uint32_t bitrate_bps);

/// The `Fdev` register value for @p fdev_hz: `fdev_hz · 2^25 / XTAL_HZ`, rounded to the nearest (19 200 Hz →
/// `0x004EA5`).
uint32_t fdev_register(uint32_t fdev_hz);

/// The `PulseShape` byte for a `bridle::PulseShape` value @p shape. @return false for a value the
/// chip has no filter for.
bool pulse_shape_register(uint8_t shape, uint8_t &out);

/// The 8 bytes of `SetModulationParams` for @p config (bit rate, pulse shape, bandwidth, deviation).
/// @param config an applied configuration: its `rx_bw_hz` is a step of the grid.
/// @param[out] out the parameter bytes, without the opcode.
/// @return false when @p config holds a value the chip has no register for.
bool modulation_params(const hal::GfskConfig &config, uint8_t (&out)[MODULATION_PARAMS_BYTES]);

/// Checks @p wanted against what the chip can do and fills @p applied with it, the receiver bandwidth
/// rounded to the grid (spec §4). A value that is 0 is not set yet and passes unchanged, except a
/// bandwidth of 0, which becomes DEFAULT_RX_BW_HZ's step. Once the bit rate, deviation, sync word and
/// `rx_capture_bytes` are all set it also checks that the registers modulation_params() and packet_params() build
/// exist, so nothing accepted here can fail when the port programs the chip. This is what
/// RadioHal::check_gfsk() does in the port and the simulator.
/// @return false when a set value is outside the chip's range.
bool apply_gfsk(const hal::GfskConfig &wanted, hal::GfskConfig &applied);

// === Frequency and packet (datasheet SetRfFrequency, SetPacketParams) ===

/// The `RfFreq` register value for @p freq_hz: `freq_hz · 2^25 / XTAL_HZ`, rounded to the nearest
/// (868.95 MHz → `0x364F3333`); computed in 64 bits.
uint32_t frequency_register(uint32_t freq_hz);

/// The bits of a preamble of @p preamble_bytes bytes, the unit `SetPacketParams` counts in; the
/// 16-bit field holds at most MAX_PREAMBLE_BYTES bytes.
constexpr uint16_t preamble_bits(uint16_t preamble_bytes) {
  return static_cast<uint16_t>(preamble_bytes * BITS_PER_BYTE);
}

/// The `PreambleDetLength` byte of `SetPacketParams` for @p bits of preamble detection (8, 16, 24 or
/// 32). @return false for another value.
bool preamble_detect_register(uint8_t bits, uint8_t &out);

/// The 9 bytes of `SetPacketParams` for a fixed-length GFSK packet of @p payload_len bytes behind a
/// preamble of @p preamble_bytes bytes: the preamble in bits, the preamble detector, the sync word in
/// bits, no address filter, fixed length, CRC off and no whitening (spec §4: `gfsk_raw` has no
/// framing).
/// @param config the applied modem params (sync word length, preamble detector).
/// @param[out] out the parameter bytes, without the opcode.
/// @return false when @p preamble_bytes exceeds MAX_PREAMBLE_BYTES or the detector length is invalid.
bool packet_params(const hal::GfskConfig &config, uint16_t preamble_bytes, uint8_t payload_len,
                   uint8_t (&out)[PACKET_PARAMS_BYTES]);

/// The applied TX power for @p requested_dbm: clamped to -9..+22 dBm, rounded to a whole dBm (the
/// chip's step).
constexpr int8_t apply_tx_power(int requested_dbm) {
  if (requested_dbm < TX_POWER_MIN_DBM)
    return TX_POWER_MIN_DBM;
  return requested_dbm > TX_POWER_MAX_DBM ? TX_POWER_MAX_DBM : static_cast<int8_t>(requested_dbm);
}

// === Fixed chip configuration (datasheet; see the port for where each is written) ===

/// `SetPaConfig` parameters for the SX1262's high-power PA: `paDutyCycle` 0x04, `hpMax` 0x07,
/// `deviceSel` 0x00 (SX1262), `paLut` 0x01. The datasheet's table for +22 dBm.
static constexpr uint8_t PA_CONFIG[4] = {0x04, 0x07, 0x00, 0x01};
/// The PA ramp time of `SetTxParams`: code 0x04 is 200 µs.
static constexpr uint8_t PA_RAMP_CODE = 0x04;
/// The PA ramp time that code stands for, in µs.
static constexpr uint32_t PA_RAMP_US = 200;
/// `CalibrateImage` bands for 863–870 MHz (datasheet table of image calibration frequencies).
static constexpr uint8_t IMAGE_CALIBRATION[2] = {0xD7, 0xDB};
/// The `SetRxTxFallbackMode` value after a transmission or a reception: standby with the crystal
/// running (`STDBY_XOSC`), so a following command does not wait for the oscillator.
static constexpr uint8_t FALLBACK_STDBY_XOSC = 0x30;
/// The receiver gain register `0x08AC` value for boosted gain (datasheet "RxGain" register).
static constexpr uint16_t REG_RX_GAIN = 0x08AC;
/// Its value for boosted gain.
static constexpr uint8_t RX_GAIN_BOOSTED = 0x96;
/// The register that holds the sync word, 8 bytes (datasheet "SyncWord" registers).
static constexpr uint16_t REG_SYNC_WORD = 0x06C0;
/// The PA clamp register of the datasheet erratum: bits 4:1 are set for better tolerance of an RF
/// mismatch.
static constexpr uint16_t REG_TX_CLAMP = 0x08D8;
/// The bits of REG_TX_CLAMP the erratum sets.
static constexpr uint8_t TX_CLAMP_BITS = 0x1E;
/// The register of the GFSK modulation quality erratum.
static constexpr uint16_t REG_TX_MODULATION = 0x0889;
/// The bit of REG_TX_MODULATION that is set for (G)FSK, as the erratum asks before every `SetTx`.
static constexpr uint8_t TX_MODULATION_BIT = 0x04;

// === Interrupts (datasheet IRQ table) ===

static constexpr uint16_t IRQ_TX_DONE = 0x0001;            ///< TxDone: the last bit went on air.
static constexpr uint16_t IRQ_RX_DONE = 0x0002;            ///< RxDone: a packet of the configured length arrived.
static constexpr uint16_t IRQ_PREAMBLE_DETECTED = 0x0004;  ///< PreambleDetected.
static constexpr uint16_t IRQ_SYNC_WORD_VALID = 0x0008;    ///< SyncWordValid: the sync word was seen.

// === Timing ===

/// From `SetTx` to the first preamble bit on air, in µs: the PA ramp and the chip's start-up.
/// The port reports a frame's start as the moment `SetTx` completed plus this, so `tx_done`'s end - start
/// measures the chip's real time on air. Measured (40 transmissions at preambles of 8 to 4096 bytes and frames of
/// 12 and 17 bytes, 0 dBm): SetTx complete to the end of the frame minus the airtime is 643 to 650 µs, median
/// 646 µs, with the chip already in STDBY_XOSC (from STDBY_RC the first transmission took 10 ms longer).
static constexpr uint16_t RAMP_UP_US = 646;

/// How long after `SetRx` the receiver listens: the chip's start-up from standby with the crystal
/// running, in µs, before a preamble can be detected. A datasheet-level value, not measured on hardware.
static constexpr uint32_t RX_ON_LATENCY_US = 100;

/// How long the RSSI needs to settle after `SetRx` for a clear-channel reading, in µs.
/// Measured two ways, the reading taken `RX_ON_LATENCY_US` plus this after `SetRx`: against a carrier of -47 dBm
/// (50 checks per value) it is within 3 dB of the 100 ms reading in 50 of 50 checks from 50 µs up; on the
/// noise floor with no carrier (100 checks per value, threshold below the floor so each check reports its
/// level) 37 to 48 of 100 readings were below the floor's range at 0 and 25 µs, 1 of 100 at 50 µs and none
/// from 75 µs up, and the mean of the readings stays within 1 dB of the 2000 µs mean (-110.5 to -112.4 dBm).
/// A single noise reading varies by 20 dB at any dwell, so it cannot be compared one by one. The constant is
/// the larger of the two shortest passing values (75 µs) plus 50 %. A carrier near the -90 dBm threshold
/// could not be made on the bench.
#ifndef KITE_RSSI_SETTLE_US
/// The settle a build uses unless the make variable `KITE_RSSI_SETTLE_US` names another, for a sweep on the bench.
#define KITE_RSSI_SETTLE_US 113
#endif
static constexpr uint32_t RSSI_SETTLE_US = KITE_RSSI_SETTLE_US;

/// After a transmission, how long before the receiver of a `then_rx` is trusted, in µs (the chip's
/// TX-to-RX turnaround plus the PA ramp-down). A datasheet-level value, not measured on hardware.
static constexpr uint32_t POST_TX_SETTLE_US = 500;

/// How long past its computed end a transmission may stay unfinished before the port reports a fault, in µs: the
/// airtime's rounding and the main loop's pass. A datasheet-level value, not measured on hardware.
static constexpr uint32_t TX_GUARD_US = 5000;

/// How long past its nominal end a received frame may stay open before the core aborts it, in µs
/// (spec §3.2 `rx_abort` reason `no_end_after_sync`). With a fixed capture length the chip raises
/// RxDone after `rx_capture_bytes` bytes whatever is on air, so this only guards against a stuck chip; what it
/// must absorb is the end edge's spread around its nominal time (9.73 to 10.32 ms after the sync edge
/// for a nominal 10.00 ms, measured on 216 frames) and how late the port's main loop services it
/// (361 to 415 µs until the core is told, same frames; the development build's `rx end` log line).
/// Twice the worst service latency is 830 µs; the floor of 3 ms is the decided minimum. Before it
/// aborts, the core also asks the port whether an end edge is pending (`RadioHal::rx_end_pending`).
static constexpr uint32_t RX_END_MARGIN_US = 3000;

// The model keeps the bounds the spec states for a `gfsk_raw` radio (spec §4 profile table).
static_assert(POST_TX_SETTLE_US + RX_ON_LATENCY_US <= bridle::profile_gfsk_raw::THEN_RX_TURNAROUND_US,
              "a then_rx turnaround exceeds the profile's bound");
static_assert(RX_ON_LATENCY_US <= bridle::profile_gfsk_raw::RX_ON_LATENCY_US,
              "rx_on listens later than the profile's bound");
static_assert(RAMP_UP_US <= bridle::profile_gfsk_raw::TX_LATENCY_US, "tx starts later than the profile's bound");
static_assert(RX_ON_LATENCY_US + RSSI_SETTLE_US + RAMP_UP_US <= bridle::profile_gfsk_raw::TX_CCA_LATENCY_US,
              "tx with cca starts later than the profile's bound");

/// Microseconds in a second, for turning a bit rate into time.
static constexpr uint64_t US_PER_S = 1000000;

/// How long the preamble detector needs, in µs, to report a preamble of the configured detector
/// length at @p bitrate_bps: the detector's @p detect_bits bit times after the receiver started.
constexpr uint32_t preamble_detect_us(uint8_t detect_bits, uint32_t bitrate_bps) {
  return bitrate_bps == 0 ? 0 : static_cast<uint32_t>((static_cast<uint64_t>(detect_bits) * US_PER_S) / bitrate_bps);
}

}  // namespace kite::models::sx1262
