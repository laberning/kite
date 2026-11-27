#pragma once

/// @file io868.h
/// @brief The io-homecontrol 868 MHz setup the tests share: its three channels, line rate, sync word, capture
/// length and the modem params a host sets for it (spec vector `set_params_io868`), so no test restates them.
/// @ingroup kite_tests

#include "core/core_commands.h"
#include "hal/radio_hal.h"

#include <cstdint>
#include <vector>

namespace kite::test::io868 {

static constexpr uint32_t CH1 = 868250000U;      ///< Channel 1 centre, in Hz.
static constexpr uint32_t CH2 = 868950000U;      ///< Channel 2 centre (the command channel), in Hz.
static constexpr uint32_t CH3 = 869850000U;      ///< Channel 3 centre, in Hz.
static constexpr uint32_t BITRATE = 38400;       ///< Line rate, in bit/s.
static constexpr uint32_t FDEV = 19200;          ///< Frequency deviation, in Hz.
static constexpr uint32_t RX_BW = 117300;        ///< Receiver bandwidth the vector asks for, in Hz.
static constexpr uint8_t RX_CAPTURE_BYTES = 48;  ///< Bytes captured after the sync word.
static constexpr uint8_t SYNC_LEN = 3;           ///< Bytes of the sync word.

/// The sync word, first byte first.
inline const std::vector<uint8_t> &sync_word() {
  static const std::vector<uint8_t> word{0x57, 0xFD, 0x99};
  return word;
}

/// The modem params of vector `set_params_io868` as a radio takes them.
inline hal::GfskConfig modem() {
  hal::GfskConfig config;
  config.bitrate_bps = BITRATE;
  config.fdev_hz = FDEV;
  config.rx_bw_hz = RX_BW;
  config.pulse_shape = static_cast<uint8_t>(bridle::PulseShape::GAUSSIAN_BT_1_0);
  for (size_t i = 0; i < sync_word().size(); i++)
    config.sync_word[i] = sync_word()[i];
  config.sync_len = SYNC_LEN;
  config.rx_capture_bytes = RX_CAPTURE_BYTES;
  return config;
}

/// The gfsk_raw params of the core for the same setup, with every required param marked set.
/// @param sync_timeout_us the wait for a sync word after a preamble; 0 is the longest wait.
inline core::GfskParams params(uint32_t sync_timeout_us = 20000) {
  core::GfskParams wanted;
  wanted.modem = modem();
  wanted.sync_timeout_us = sync_timeout_us;
  wanted.set = core::gfsk::required::ALL;
  return wanted;
}

}  // namespace kite::test::io868
