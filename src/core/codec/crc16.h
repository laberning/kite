#pragma once

/// @file crc16.h
/// @brief CRC-16/KERMIT, the Bridle message checksum (spec §2.2).
/// @ingroup kite_codec

#include <cstddef>
#include <cstdint>

namespace kite::codec {

/// CRC-16/KERMIT (polynomial 0x1021 reflected = 0x8408, init 0, no final XOR) over @p data. The same
/// algorithm as the 802.15.4 FCS, so one routine serves the link and any radio without a hardware FCS.
uint16_t crc16_kermit(const uint8_t *data, size_t len);

}  // namespace kite::codec
