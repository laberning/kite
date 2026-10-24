#pragma once

/// @file xiao_nrf52840_sx1262.h
/// @brief The pins of the pin-header Wio-SX1262 stacked on a Seeed XIAO nRF52840. The UART and the LED
/// are the plain board's (xiao_nrf52840.h, which `main.cpp` includes with this file): a board file
/// includes nothing of the project.
/// @ingroup kite_ports

#include <cstdint>

namespace kite::board {

/// The `board` info TLV of `ready` for this build.
static constexpr const char *SX1262_BOARD_NAME = "xiao-nrf52840-sx1262";

// Pins are nRF numbers (`32 * port + bit`). The pads D0..D10 of the XIAO are P0.02, P0.03, P0.28,
// P0.29, P0.04, P0.05, P1.11, P1.12, P1.13, P1.14, P1.15 (Seeed's variant, `g_ADigitalPinMap`, the
// source xiao_nrf52840.h cites). The Wio-SX1262 comes in two pinouts; this is the pin-header one that
// stacks on the XIAO's own pads (the 30-pin board-to-board one uses D3, D0, D1, D2, D4 for NSS, DIO1,
// BUSY, RESET and RXEN instead). A wrong reading of the pinout shows at bring-up as a BUSY that never
// falls or an all-ones status.

/// SX1262 chip select: pad D4, P0.04.
static constexpr uint8_t SX1262_NSS_PIN = 4;
/// SX1262 DIO1 (the interrupt line): pad D1, P0.03.
static constexpr uint8_t SX1262_DIO1_PIN = 3;
/// SX1262 BUSY: pad D3, P0.29.
static constexpr uint8_t SX1262_BUSY_PIN = 29;
/// SX1262 NRESET: pad D2, P0.28.
static constexpr uint8_t SX1262_RESET_PIN = 28;
/// The module's RF switch enable for the receive path: pad D5, P0.05.
static constexpr uint8_t SX1262_RXEN_PIN = 5;
/// SPI clock: pad D8, P1.13.
static constexpr uint8_t SX1262_SCK_PIN = 32 + 13;
/// SPI MISO: pad D9, P1.14.
static constexpr uint8_t SX1262_MISO_PIN = 32 + 14;
/// SPI MOSI: pad D10, P1.15.
static constexpr uint8_t SX1262_MOSI_PIN = 32 + 15;
/// The `SetDio3AsTcxoCtrl` voltage code of the module's TCXO: 0x02 is 1.8 V.
static constexpr uint8_t SX1262_TCXO_VOLTAGE_CODE = 0x02;

}  // namespace kite::board
