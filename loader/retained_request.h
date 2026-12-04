#pragma once

/// @file retained_request.h
/// @brief How the loader reads the application's request for it across a reset.
/// @ingroup kite_loader

#include "models/nrf52840_loader.h"

#include <cstdint>

namespace kite::loader {

/// Reads the retained register @p reg (`POWER->GPREGRET2`) and clears it when it holds the request of `enter_loader`,
/// so the request is served once: the next reset starts the application again. Any other value is left as it is,
/// because it is not the loader's. Taking the request before anything else runs means a loader that is itself
/// reset, by a host or by a power cut during an update, starts by the state page alone.
/// @return true when the application asked for the loader.
[[nodiscard]] inline bool take_loader_request(volatile uint32_t &reg) {
  const bool requested = (reg & models::nrf52840::GPREGRET2_MASK) == models::nrf52840::LOADER_REQUEST_GPREGRET2;
  if (requested)
    reg = 0;
  return requested;
}

}  // namespace kite::loader
