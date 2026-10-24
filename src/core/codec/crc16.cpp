/// @file crc16.cpp
/// @brief CRC-16/KERMIT, bitwise: 255-byte messages at most, so a table would buy little.
/// @ingroup kite_codec

#include "core/codec/crc16.h"

#include "core/codec/byte_io.h"

namespace kite::codec {

/// The CRC-16/KERMIT polynomial 0x1021, bit-reversed for an LSB-first CRC.
static constexpr uint16_t POLY_REFLECTED = 0x8408;

uint16_t crc16_kermit(const uint8_t *data, size_t len) {
  uint16_t crc = 0;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (unsigned bit = 0; bit < BITS_PER_BYTE; bit++)
      crc = (crc & 1U) != 0 ? static_cast<uint16_t>((crc >> 1) ^ POLY_REFLECTED) : static_cast<uint16_t>(crc >> 1);
  }
  return crc;
}

}  // namespace kite::codec
