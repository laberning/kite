#pragma once

/// @file nrf52840_loader.h
/// @brief What the application and the loader of an nRF52840 board agree on besides the flash layout: how the
/// application asks for the loader across a reset.
/// @ingroup kite_models

#include <cstdint>

namespace kite::models::nrf52840 {

/// The value the application leaves in `POWER->GPREGRET2` before it resets to ask for the loader (`enter_loader`,
/// spec §3.3). The register survives a soft reset; the loader reads it and clears it, so the next reset starts the
/// application again. 0 is the register's value after a power-up, so "no request" is never this value. The UF2
/// bootloader keeps `GPREGRET` for its own magics and does not take this one for its own.
/// \todo Confirm on a board that the bootloader leaves `GPREGRET2` untouched on its way to the loader.
static constexpr uint8_t LOADER_REQUEST_GPREGRET2 = 0x4C;

}  // namespace kite::models::nrf52840
