#pragma once

/// @file nrf52840_spim.h
/// @brief How long a SPIM transfer may take: the transfer time of the longest frame at the configured SPI clock and a
/// named margin. The port waits for the `END` event for no longer than this.
///
/// Source: nRF52840 Product Specification, chapter "SPIM — Serial peripheral interface master with EasyDMA" (a byte
/// is eight `SCK` periods, TX and RX run in the same transfer). The time from the `START` task to the first `SCK` edge
/// has no figure of its own here: SPIM_WAIT_MARGIN_US carries it.
/// @ingroup kite_models

#include <cstddef>
#include <cstdint>

namespace kite::models::nrf52840 {

/// What the wait for `END` allows on top of the transfer time, in µs: the time from `START` to the first `SCK` edge
/// and the interrupts that run during the wait. The wait runs in the main loop with every interrupt enabled, so a
/// handler that runs meanwhile (the radio's, the USB task's, a critical section of up to 100 µs, ADR 0005) stretches
/// the wait without the transfer taking longer: the margin is ten times that budget, so the wait fails only for a SPIM
/// that does not finish, never for one that an interrupt kept the CPU from noticing.
static constexpr uint32_t SPIM_WAIT_MARGIN_US = 1000;

/// The datasheet's time for @p bytes bytes at @p clock_hz of `SCK`, in µs, rounded up: eight `SCK` periods per byte.
constexpr uint32_t spim_transfer_us(size_t bytes, uint32_t clock_hz) {
  const uint64_t bits = static_cast<uint64_t>(bytes) * 8U;
  return static_cast<uint32_t>((bits * 1000000U + clock_hz - 1U) / clock_hz);
}

/// The longest the wait for `END` of a transfer of @p bytes bytes at @p clock_hz of `SCK` lasts: the transfer's time
/// and SPIM_WAIT_MARGIN_US, in µs. A transfer that has not ended by then is a fault.
constexpr uint32_t spim_wait_limit_us(size_t bytes, uint32_t clock_hz) {
  return spim_transfer_us(bytes, clock_hz) + SPIM_WAIT_MARGIN_US;
}

}  // namespace kite::models::nrf52840
