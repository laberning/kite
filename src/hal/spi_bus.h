#pragma once

/// @file spi_bus.h
/// @brief The wires between the MCU and a Semtech SX126x radio: the SPI, the pins and the timestamp of
/// the interrupt line. A radio port implements the chip's command set over it, so that logic builds
/// and is tested on the host against a scripted bus, and only the bus is chip-specific code.
/// @ingroup kite_hal

#include <cstddef>
#include <cstdint>

namespace kite::hal {

/// @brief One SX126x radio's SPI bus, BUSY, RESET, RF-switch and DIO1 pins.
///
/// All calls come from the main loop, never from an interrupt and never inside a critical section
/// (ADR 0009): a transfer waits for the chip and may take tens of µs. The only thing that happens in
/// interrupt context is the hardware capture of the DIO1 edge, which take_dio1_edge() hands over.
class SpiBus {
 public:
  virtual ~SpiBus() = default;

  /// One chip-select frame: waits for BUSY to fall, asserts NSS, clocks @p len bytes out of @p tx while
  /// clocking the same number into @p rx, releases NSS.
  /// @param tx bytes to send: the opcode first (spec of the chip: SX1261/2 datasheet, "SPI interface").
  /// @param rx where the bytes clocked in go; may be null when the reply is not wanted.
  /// @return false when BUSY did not fall within the chip's limit (the chip is not answering; nothing was clocked)
  ///         or the bus did not finish the frame within the time its clock allows (the bus is stuck): the port
  ///         reports a radio fault either way.
  virtual bool transfer(const uint8_t *tx, uint8_t *rx, size_t len) = 0;

  /// Pulses the RESET pin low long enough for the chip to restart and waits for BUSY to fall.
  /// @return false when BUSY did not fall.
  virtual bool reset_chip() = 0;

  /// Drives the board's RF switch enable for receiving (high) or not (low); the chip's DIO2 switches the
  /// transmit side by itself.
  virtual void set_rx_enable(bool on) = 0;

  /// Takes the oldest rising edge of DIO1 that the hardware captured and the port has not seen.
  /// @param[out] t_us when the edge happened, on the `t_us` clock, to the µs: a hardware timer captured
  ///        it, so it does not depend on when the main loop got round to asking.
  /// @return false when no edge is pending.
  virtual bool take_dio1_edge(uint32_t &t_us) = 0;

  /// True when an edge is captured and take_dio1_edge() has not handed it over yet. Safe to call from
  /// an interrupt: it only reads the capture flag.
  [[nodiscard]] virtual bool dio1_edge_pending() const = 0;

  /// Blocks for @p us µs. Only the chip's initialisation uses it (reset, TCXO start-up).
  virtual void delay_us(uint32_t us) = 0;
};

}  // namespace kite::hal
