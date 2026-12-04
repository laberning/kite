#pragma once

/// @file uarte_baud.h
/// @brief The baud rate of the Bridle UART binding on the nRF52840 and its UARTE register value. The application's
/// link and the loader's link read it here, so a build that names another rate (ADR 0008) names it for both.
/// @ingroup kite_ports

#include <nrf.h>

#include <cstdint>

namespace kite::ports::nrf52840 {

/// The UART's baud rate: the spec's 1 Mbaud unless the build names another (`KITE_UART_BAUD`).
#ifdef KITE_UART_BAUD
static constexpr uint32_t UART_BAUD = KITE_UART_BAUD;
#else
static constexpr uint32_t UART_BAUD = 1000000;
#endif

/// The UARTE `BAUDRATE` register value for @p baud: the rates the chip offers that a bench adapter can send. 0 for any
/// other rate, which the static_assert below turns into a compile error, never a silent fallback.
constexpr uint32_t baudrate_register(uint32_t baud) {
  switch (baud) {
    case 115200:
      return UARTE_BAUDRATE_BAUDRATE_Baud115200;
    case 230400:
      return UARTE_BAUDRATE_BAUDRATE_Baud230400;
    case 460800:
      return UARTE_BAUDRATE_BAUDRATE_Baud460800;
    case 921600:
      return UARTE_BAUDRATE_BAUDRATE_Baud921600;
    case 1000000:
      return UARTE_BAUDRATE_BAUDRATE_Baud1M;
    default:
      return 0;
  }
}
static_assert(baudrate_register(UART_BAUD) != 0, "KITE_UART_BAUD must be 115200, 230400, 460800, 921600 or 1000000");

}  // namespace kite::ports::nrf52840
