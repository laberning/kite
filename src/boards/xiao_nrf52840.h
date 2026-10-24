#pragma once

/// @file xiao_nrf52840.h
/// @brief Seeed XIAO nRF52840: its name, the pins of the Bridle UART and the LED.
/// @ingroup kite_ports

#include <cstdint>

namespace kite::board {

/// The `board` info TLV of `ready`: identifies the build to the host and in logs.
static constexpr const char *NAME = "xiao-nrf52840";

// Pins are nRF numbers (`32 * port + bit`). The Adafruit core has no XIAO variant, so the numbers
// come from Seeed's own variant for it (`Seeed_XIAO_nRF52840/variant.cpp`, `g_ADigitalPinMap`) and
// its schematic: the pads marked D6 (TX) and D7 (RX) are P1.11 and P1.12.

/// UART receive: pad D7, P1.12. Wire it to the ESP32's UART TX.
static constexpr uint8_t UART_RX_PIN = 32 + 12;
/// UART transmit: pad D6, P1.11. Wire it to the ESP32's UART RX.
static constexpr uint8_t UART_TX_PIN = 32 + 11;
/// The red LED of the RGB LED: P0.26.
static constexpr uint8_t LED_PIN = 26;
/// The XIAO's LEDs are wired to 3.3 V: driving the pin low lights them.
static constexpr bool LED_ACTIVE_LOW = true;

}  // namespace kite::board
