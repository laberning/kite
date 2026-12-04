#pragma once

/// @file gpio.h
/// @brief Pins by nRF number, and the few GPIO operations the port needs.
/// @ingroup kite_ports

#include <nrf.h>  // NRF_P0, NRF_P1 and the PIN_CNF fields (the loader uses this header without the Arduino core)

#include <cstdint>

namespace kite::ports::nrf52840 {

/// A pin by its nRF number: `32 * port + bit`, so P1.11 is 43. The board headers name pins this way
/// (`src/boards/`); the Arduino pin tables of the core are not used because the XIAO has no
/// variant of its own in the Adafruit core.
using PinNumber = uint8_t;

/// Pins per GPIO port.
static constexpr uint8_t PINS_PER_PORT = 32;

/// The GPIO port register block that holds @p pin.
inline NRF_GPIO_Type *port_of(PinNumber pin) { return pin >= PINS_PER_PORT ? NRF_P1 : NRF_P0; }

/// The bit of @p pin inside its port's registers.
inline uint32_t bit_of(PinNumber pin) { return pin % PINS_PER_PORT; }

/// Makes @p pin an output driving @p high.
inline void configure_output(PinNumber pin, bool high) {
  NRF_GPIO_Type *port = port_of(pin);
  const uint32_t bit = bit_of(pin);
  if (high)
    port->OUTSET = 1UL << bit;
  else
    port->OUTCLR = 1UL << bit;
  port->PIN_CNF[bit] =
      (GPIO_PIN_CNF_DIR_Output << GPIO_PIN_CNF_DIR_Pos) | (GPIO_PIN_CNF_INPUT_Disconnect << GPIO_PIN_CNF_INPUT_Pos);
}

/// Makes @p pin an input with the pull-up on. A UART receive line idles high, so a floating line
/// (nothing wired yet) reads as idle and never produces phantom bytes.
inline void configure_input_pullup(PinNumber pin) {
  port_of(pin)->PIN_CNF[bit_of(pin)] = (GPIO_PIN_CNF_DIR_Input << GPIO_PIN_CNF_DIR_Pos) |
                                       (GPIO_PIN_CNF_INPUT_Connect << GPIO_PIN_CNF_INPUT_Pos) |
                                       (GPIO_PIN_CNF_PULL_Pullup << GPIO_PIN_CNF_PULL_Pos);
}

/// Drives the output @p pin high or low.
inline void write(PinNumber pin, bool high) {
  if (high)
    port_of(pin)->OUTSET = 1UL << bit_of(pin);
  else
    port_of(pin)->OUTCLR = 1UL << bit_of(pin);
}

/// @brief One LED on a pin.
class StatusLed {
 public:
  /// An LED on @p pin that lights when the pin is driven low if @p active_low, high otherwise.
  /// Touches no hardware until begin(), so it can be a global: the Adafruit core's `init()` drives
  /// every pin high after the constructors have run.
  StatusLed(PinNumber pin, bool active_low) : pin_(pin), active_low_(active_low) {}

  /// Makes the pin an output with the LED off.
  void begin() { configure_output(pin_, active_low_); }

  /// Lights the LED, or turns it off.
  void set(bool on) { write(pin_, on != active_low_); }

 private:
  PinNumber pin_;    ///< The LED's pin.
  bool active_low_;  ///< True when driving the pin low lights the LED.
};

}  // namespace kite::ports::nrf52840
