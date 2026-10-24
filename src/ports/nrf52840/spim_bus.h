#pragma once

/// @file spim_bus.h
/// @brief hal::SpiBus on the nRF52840: a SPIM instance with EasyDMA for the SX126x's SPI, GPIO for NSS,
/// BUSY, RESET and the RF switch, and a hardware capture of the DIO1 edge into the `t_us` timer.
/// @ingroup kite_ports

#include "hal/spi_bus.h"
#include "ports/nrf52840/gpio.h"

#include <cstddef>
#include <cstdint>

namespace kite::ports::nrf52840 {

/// The pins of the SX126x module, as nRF pin numbers (`32 * port + bit`, see gpio.h).
struct SpimPins {
  PinNumber sck;    ///< SPI clock.
  PinNumber mosi;   ///< Data to the chip.
  PinNumber miso;   ///< Data from the chip.
  PinNumber nss;    ///< Chip select, active low, driven by software around each frame.
  PinNumber busy;   ///< BUSY from the chip: high while it processes a command.
  PinNumber reset;  ///< NRESET to the chip, active low.
  PinNumber rx_en;  ///< RF switch enable for the receive path.
  PinNumber dio1;   ///< DIO1 from the chip: the interrupt line the port timestamps.
};

/// @brief The SX126x's wires on an nRF52840.
///
/// **SPI.** SPIM2 at 8 MHz, mode 0, EasyDMA, polled to its END event: a frame of a few bytes takes under
/// 10 µs, one of 48 bytes about 60 µs, in the main loop with every interrupt enabled (a 2.4 GHz
/// strobe is never held up by it). The frame is copied through RAM buffers of the bus, since EasyDMA
/// reads RAM only and a caller's constant array may live in flash.
///
/// **BUSY.** transfer() waits for the pin to fall before it asserts NSS, and pauses 2 µs after NSS is
/// released: the chip raises BUSY a few hundred ns after NSS, and a next frame that looked at the pin
/// at once would see the old level and go in while the chip is still busy.
///
/// **DIO1.** A GPIOTE channel in event mode watches the pin's rising edge and a PPI channel connects its
/// event to a capture of TIMER3, so the time of the edge is latched by hardware. take_dio1_edge() polls
/// the event flag. DIO1 stays high until the port clears the chip's IRQ word, so a second edge cannot
/// come before the port has handled the first: one capture register is enough and no interrupt is used
/// (GPIOTE's interrupt belongs to the Adafruit core, which `attachInterrupt` needs).
class SpimBus final : public hal::SpiBus {
 public:
  /// A bus on @p pins. Touches no hardware until begin().
  explicit SpimBus(const SpimPins &pins) : pins_(pins) {}

  /// Configures the pins, SPIM2, the GPIOTE channel and the PPI channel. Call once after the platform
  /// has started the timer.
  void begin();

  bool transfer(const uint8_t *tx, uint8_t *rx, size_t len) override;
  bool reset_chip() override;
  void set_rx_enable(bool on) override;
  bool take_dio1_edge(uint32_t &t_us) override;
  [[nodiscard]] bool dio1_edge_pending() const override;
  void delay_us(uint32_t us) override;

 private:
  /// Waits for BUSY to read @p level, for at most BUSY_TIMEOUT_US. @return false on a timeout.
  bool wait_busy_(bool level) const;

  SpimPins pins_;  ///< The module's pins.
};

}  // namespace kite::ports::nrf52840
