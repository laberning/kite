#pragma once

/// @file nrf52840_reset.h
/// @brief The nRF52840's reset reason register as the Bridle `reset_cause`: the one mapping that the application and
/// the loader both report in their `ready`.
///
/// Source: the nRF52840 Product Specification, chapter "POWER" (register `RESETREAS`).
/// @ingroup kite_models

#include "bridle_protocol.h"

#include <cstdint>

namespace kite::models::nrf52840 {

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
