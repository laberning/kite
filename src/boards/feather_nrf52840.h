#pragma once

/// @file feather_nrf52840.h
/// @brief Adafruit Feather nRF52840 Express: its name, the pins of the Bridle UART and the LED.
/// @ingroup kite_ports

#include <cstdint>

namespace kite::board {

/// The `board` info TLV of `ready`: identifies the build to the host and in logs.
static constexpr const char *NAME = "feather-nrf52840";

// Pins are nRF numbers (`32 * port + bit`). Source: the Adafruit core's
// `variants/feather_nrf52840_express/variant.cpp` (`g_ADigitalPinMap`) and `variant.h`
// (`PIN_SERIAL1_RX`/`TX`, `PIN_LED1`).

/// UART receive: pin RX (D1), P0.24. Wire it to the ESP32's UART TX.
static constexpr uint8_t UART_RX_PIN = 24;
/// UART transmit: pin TX (D0), P0.25. Wire it to the ESP32's UART RX.
static constexpr uint8_t UART_TX_PIN = 25;
/// The red LED (LED1, labelled `#13`): D3, P1.15.
static constexpr uint8_t LED_PIN = 32 + 15;
/// True when driving @ref LED_PIN low lights the LED (`LED_STATE_ON` is 1 in `variant.h`: it does not).
static constexpr bool LED_ACTIVE_LOW = false;

}  // namespace kite::board
