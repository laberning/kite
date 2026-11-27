/// @file sx1262_gfsk.cpp
/// @brief The SX1262 GFSK model (see the header).
/// @ingroup kite_models

#include "models/sx1262_gfsk.h"

namespace kite::models::sx1262 {

namespace {

/// The receiver bandwidth grid of the datasheet's GFSK table, narrowest first (double-sided
/// bandwidths in Hz and their register bytes).
constexpr BandwidthStep BANDWIDTH_STEPS[] = {
    {4800, 0x1F},   {5800, 0x17},   {7300, 0x0F},   {9700, 0x1E},   {11700, 0x16},  {14600, 0x0E},  {19500, 0x1D},
    {23400, 0x15},  {29300, 0x0D},  {39000, 0x1C},  {46900, 0x14},  {58600, 0x0C},  {78200, 0x1B},  {93800, 0x13},
    {117300, 0x0B}, {156200, 0x1A}, {187200, 0x12}, {234300, 0x0A}, {312000, 0x19}, {373600, 0x11}, {467000, 0x09},
};

/// The `PulseShape` bytes of the datasheet, indexed by `bridle::PulseShape`.
constexpr uint8_t PULSE_SHAPE_REGISTERS[] = {0x00, 0x08, 0x09, 0x0A, 0x0B};

/// Where the fields sit in the parameter blocks of `SetModulationParams` and `SetPacketParams`.
constexpr size_t BITRATE_AT = 0;           ///< Modulation: the 3-byte bit rate register.
constexpr size_t BITRATE_BYTES = 3;        ///< Modulation: its length.
constexpr size_t PULSE_SHAPE_AT = 3;       ///< Modulation: the pulse shape byte.
constexpr size_t BANDWIDTH_AT = 4;         ///< Modulation: the receiver bandwidth byte.
constexpr size_t FDEV_AT = 5;              ///< Modulation: the 3-byte deviation register.
constexpr size_t FDEV_BYTES = 3;           ///< Modulation: its length.
constexpr size_t PREAMBLE_BITS_AT = 0;     ///< Packet: the 2-byte preamble length in bits.
constexpr size_t PREAMBLE_BITS_BYTES = 2;  ///< Packet: its length.
constexpr size_t DETECTOR_AT = 2;          ///< Packet: the preamble detector byte.
constexpr size_t SYNC_BITS_AT = 3;         ///< Packet: the sync word length in bits.
constexpr size_t ADDRESS_FILTER_AT = 4;    ///< Packet: the address filter byte.
constexpr size_t PACKET_TYPE_AT = 5;       ///< Packet: fixed or variable length.
constexpr size_t PAYLOAD_LEN_AT = 6;       ///< Packet: the payload length.
constexpr size_t CRC_TYPE_AT = 7;          ///< Packet: the CRC type.
constexpr size_t WHITENING_AT = 8;         ///< Packet: the whitening byte.
/// Preamble detector lengths, in bytes of detection: 1 to 4 (8 to 32 bits).
constexpr unsigned DETECTOR_MAX_BYTES = 4;
/// `fdev_hz · 2^25`: the shift that turns Hz into the chip's frequency step (`XTAL_HZ / 2^25`).
constexpr unsigned FREQUENCY_SHIFT = 25;
/// The `PreambleDetLength` byte for 8 bits of detection; 16, 24 and 32 bits are the next three.
constexpr uint8_t PREAMBLE_DETECT_8_BITS = 0x04;
/// The `PreambleDetLength` byte for 32 bits, the longest.
constexpr uint8_t PREAMBLE_DETECT_32_BITS = 0x07;
/// The packet type byte of fixed-length packets.
constexpr uint8_t PACKET_FIXED_LENGTH = 0x00;
/// The `CRCType` byte for no CRC.
constexpr uint8_t CRC_OFF = 0x01;
/// The `Whitening` byte for no whitening.
constexpr uint8_t WHITENING_OFF = 0x00;
/// The `AddrComp` byte for no address filtering.
constexpr uint8_t ADDRESS_FILTER_OFF = 0x00;
/// Bit rate register: `32 · XTAL_HZ / bitrate`; the 32 is the chip's constant.
constexpr uint64_t BITRATE_NUMERATOR = 32ULL * XTAL_HZ;

/// Writes the lowest @p bytes bytes of @p value to @p out, most significant first, as the chip's
/// registers are.
void put_big_endian(uint32_t value, uint8_t *out, size_t bytes) {
  for (size_t i = 0; i < bytes; i++)
    out[i] = static_cast<uint8_t>(value >> (BITS_PER_BYTE * (bytes - 1 - i)));
}

}  // namespace

hal::RadioInfo radio_info() {
  hal::RadioInfo info;
  info.profiles = bridle::phy_profiles::GFSK_RAW;
  info.band_min_hz = BAND_MIN_HZ;
  info.band_max_hz = BAND_MAX_HZ;
  info.tx_power_min_dbm = TX_POWER_MIN_DBM;
  info.tx_power_max_dbm = TX_POWER_MAX_DBM;
  info.max_payload_bytes = MAX_PAYLOAD_BYTES;
  info.chip = bridle::Chip::SX1262;
  info.caps = bridle::radio_caps::RX_SCAN | bridle::radio_caps::CCA;
  info.max_preamble_bytes = MAX_PREAMBLE_BYTES;
  info.ramp_up_us = RAMP_UP_US;
  info.rssi_ready_us = RX_ON_LATENCY_US + RSSI_SETTLE_US;
  return info;
}

bool rx_bandwidth_step(uint32_t requested_hz, BandwidthStep &out) {
  for (const BandwidthStep &step : BANDWIDTH_STEPS) {
    if (step.hz >= requested_hz) {
      out = step;
      return true;
    }
  }
  return false;
}

uint32_t bitrate_register(uint32_t bitrate_bps) {
  return static_cast<uint32_t>((BITRATE_NUMERATOR + bitrate_bps / 2U) / bitrate_bps);
}

uint32_t fdev_register(uint32_t fdev_hz) {
  return static_cast<uint32_t>(((static_cast<uint64_t>(fdev_hz) << FREQUENCY_SHIFT) + XTAL_HZ / 2U) / XTAL_HZ);
}

uint32_t frequency_register(uint32_t freq_hz) {
  return static_cast<uint32_t>(((static_cast<uint64_t>(freq_hz) << FREQUENCY_SHIFT) + XTAL_HZ / 2U) / XTAL_HZ);
}

bool pulse_shape_register(uint8_t shape, uint8_t &out) {
  if (shape >= sizeof(PULSE_SHAPE_REGISTERS))
    return false;
  out = PULSE_SHAPE_REGISTERS[shape];
  return true;
}

bool modulation_params(const hal::GfskConfig &config, uint8_t (&out)[MODULATION_PARAMS_BYTES]) {
  BandwidthStep bandwidth{};
  uint8_t shape = 0;
  if (config.bitrate_bps < BITRATE_MIN_BPS || config.bitrate_bps > BITRATE_MAX_BPS || config.fdev_hz == 0 ||
      config.fdev_hz > FDEV_MAX_HZ || !pulse_shape_register(config.pulse_shape, shape) ||
      !rx_bandwidth_step(config.rx_bw_hz, bandwidth) || bandwidth.hz != config.rx_bw_hz) {
    return false;
  }
  put_big_endian(bitrate_register(config.bitrate_bps), out + BITRATE_AT, BITRATE_BYTES);
  out[PULSE_SHAPE_AT] = shape;
  out[BANDWIDTH_AT] = bandwidth.reg;
  put_big_endian(fdev_register(config.fdev_hz), out + FDEV_AT, FDEV_BYTES);
  return true;
}

bool apply_gfsk(const hal::GfskConfig &wanted, hal::GfskConfig &applied) {
  applied = wanted;
  uint8_t shape = 0;
  if ((wanted.bitrate_bps != 0 && (wanted.bitrate_bps < BITRATE_MIN_BPS || wanted.bitrate_bps > BITRATE_MAX_BPS)) ||
      wanted.fdev_hz > FDEV_MAX_HZ || !pulse_shape_register(wanted.pulse_shape, shape)) {
    return false;
  }
  BandwidthStep bandwidth{};
  if (!rx_bandwidth_step(wanted.rx_bw_hz == 0 ? DEFAULT_RX_BW_HZ : wanted.rx_bw_hz, bandwidth))
    return false;
  applied.rx_bw_hz = bandwidth.hz;
  // Everything the port programs from a complete set must exist: it cannot refuse later (spec §4).
  if (applied.bitrate_bps != 0 && applied.fdev_hz != 0 && applied.sync_len != 0 && applied.rx_capture_bytes != 0) {
    uint8_t modulation[MODULATION_PARAMS_BYTES];
    uint8_t packet[PACKET_PARAMS_BYTES];
    return modulation_params(applied, modulation) &&
           packet_params(applied, bridle::profile_gfsk_raw::STANDARD_PREAMBLE_BYTES, applied.rx_capture_bytes, packet);
  }
  return true;
}

bool preamble_detect_register(uint8_t bits, uint8_t &out) {
  if (bits % BITS_PER_BYTE != 0 || bits < BITS_PER_BYTE || bits > BITS_PER_BYTE * DETECTOR_MAX_BYTES)
    return false;
  out = static_cast<uint8_t>(PREAMBLE_DETECT_8_BITS + (bits / BITS_PER_BYTE) - 1);
  static_assert(PREAMBLE_DETECT_8_BITS + DETECTOR_MAX_BYTES - 1 == PREAMBLE_DETECT_32_BITS,
                "the four detector lengths are consecutive");
  return true;
}

bool packet_params(const hal::GfskConfig &config, uint16_t preamble_bytes, uint8_t payload_len,
                   uint8_t (&out)[PACKET_PARAMS_BYTES]) {
  uint8_t detector = 0;
  if (preamble_bytes > MAX_PREAMBLE_BYTES || !preamble_detect_register(config.preamble_detect_bits, detector))
    return false;
  put_big_endian(preamble_bits(preamble_bytes), out + PREAMBLE_BITS_AT, PREAMBLE_BITS_BYTES);
  out[DETECTOR_AT] = detector;
  out[SYNC_BITS_AT] = static_cast<uint8_t>(config.sync_len * BITS_PER_BYTE);
  out[ADDRESS_FILTER_AT] = ADDRESS_FILTER_OFF;
  out[PACKET_TYPE_AT] = PACKET_FIXED_LENGTH;
  out[PAYLOAD_LEN_AT] = payload_len;
  out[CRC_TYPE_AT] = CRC_OFF;
  out[WHITENING_AT] = WHITENING_OFF;
  return true;
}

}  // namespace kite::models::sx1262
