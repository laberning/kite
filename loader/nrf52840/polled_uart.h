#pragma once

/// @file polled_uart.h
/// @brief The loader's UART: the Bridle binding (spec §2.1) on UARTE1, polled, continuous EasyDMA reception.
/// @ingroup kite_loader

#include "core/uart_timing.h"
#include "hal/link_hal.h"
#include "polled_receiver.h"
#include "ports/nrf52840/gpio.h"
#include "ports/nrf52840/uarte_baud.h"

#include <cstddef>
#include <cstdint>

namespace kite::loader {

/// @brief The UARTE1 and TIMER1 registers behind PolledReceiver (the seam's real side).
class UarteRegs {
 public:
  /// Points the receiver at @p first, sets the shortcut and starts it.
  void start(uint8_t *first, size_t size);
  /// Names the buffer of the transfer the shortcut starts next.
  void set_next(uint8_t *buffer, size_t size);
  /// The byte counter, latched and read.
  uint32_t read_count();
  /// The loader clock.
  uint32_t now_us();
  /// True if `ERRORSRC.OVERRUN` was set since the last call.
  bool take_overrun();
  /// True if `ENDRX` was raised since the last call, with the count captured at it and `RXD.AMOUNT`.
  bool take_endrx(uint32_t &count_at_end, size_t &amount);
  /// True if `RXSTARTED` was raised since the last call.
  bool take_rxstarted();
};

/// @brief A LinkHal over UARTE1 with the pins and baud rate of the application's link, and no interrupt.
///
/// **Reception** is the application's (`UarteLink`): the receiver is never stopped and runs through two EasyDMA
/// buffers with a hardware byte count, so no byte depends on the depth of the UARTE's receive FIFO or on how soon a
/// next transfer is started. read() does the interrupt handler's work too (PolledReceiver), because the loader has no
/// interrupt and no runtime. Its deadline is one buffer's time, 640 µs at 1 Mbaud, while the host sends; what takes
/// long in the loader (an erase, the hash) happens between a command and its reply, when the host waits (spec §3.3).
/// Losses are counted (rx_lost()), and a frame a loss hit fails its CRC and is asked for again (spec §7).
///
/// **Transmission.** write() copies into a buffer and starts one DMA transfer; it returns 0 while the previous one
/// runs, and until two character times have passed since begin() took the pin (spec §2.2), so the boot `ready` never
/// starts in the pin's first moments (the loader offers it again on every pass). tx_idle() is true one character time
/// after the end of the last transfer, as in the application's link (`UarteLink`): `ENDTX` does not promise that the
/// last stop bit has left the pin.
///
/// **Hand-over.** stop() stops the receiver, the transmitter, the shortcut, the byte counter and the PPI channels
/// and disables the UARTE, so no DMA writes into RAM that the application is about to use. It does not restore reset
/// values: the pins, `PSEL`, `BAUDRATE`, `CONFIG`, the timer's mode and the channels' endpoints stay as the loader set
/// them, and the application's link sets every one of them again (`UarteLink::begin()`). The loader waits for
/// tx_idle() before it hands over, so no transmission is under way.
class PolledUart final : public hal::LinkHal {
 public:
  /// Bytes one write() can take; a write that does not fit is taken in parts.
  static constexpr size_t TX_CAPACITY = 160;

  /// A link on @p rx_pin and @p tx_pin (nRF pin numbers). Touches no hardware until begin().
  PolledUart(ports::nrf52840::PinNumber rx_pin, ports::nrf52840::PinNumber tx_pin);

  /// Configures the pins and UARTE1 and starts receiving. The clock (loader_clock.h) runs.
  void begin();

  /// Stops the receiver and the transmitter and disables UARTE1 (see the class text).
  void stop();

  size_t read(uint8_t *buffer, size_t capacity) override;
  size_t write(const uint8_t *data, size_t length) override;
  [[nodiscard]] bool tx_idle() const override;

  /// Bytes the receiver could not keep since begin().
  [[nodiscard]] uint32_t rx_lost() const { return rx_.lost(); }

 private:
  ports::nrf52840::PinNumber rx_pin_;    ///< The receive pin.
  ports::nrf52840::PinNumber tx_pin_;    ///< The transmit pin.
  UarteRegs regs_;                       ///< The receiver's registers.
  PolledReceiver<UarteRegs> rx_;         ///< The reception (see the class text).
  uint8_t tx_buffer_[TX_CAPACITY] = {};  ///< The bytes of the transfer in flight.
  core::TxIdleGate tx_gate_;             ///< Holds the first write back until the idle gap since begin() has passed.
  mutable bool tx_busy_ = false;         ///< A transfer was started and tx_idle() has not yet seen its end settle.
  mutable bool endtx_seen_ = false;      ///< tx_idle() has seen `ENDTX` of the transfer in flight.
  mutable uint32_t endtx_seen_us_ = 0;   ///< When tx_idle() first saw that `ENDTX`, on the loader clock.
};

}  // namespace kite::loader
