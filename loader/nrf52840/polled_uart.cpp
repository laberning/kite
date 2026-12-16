/// @file polled_uart.cpp
/// @brief The loader's polled UARTE1 link (see the header).
/// @ingroup kite_loader

#include "polled_uart.h"

#include "core/time.h"
#include "core/uart_timing.h"
#include "loader_clock.h"
#include "models/nrf52840_uarte_rx.h"
#include "ports/nrf52840/uarte_rx_counter.h"

#include <algorithm>
#include <cstring>

namespace kite::loader {

namespace {

/// The instance the application's link uses too; UARTE0 belongs to the Adafruit core's `Serial1`.
NRF_UARTE_Type *const UART = NRF_UARTE1;

/// Pin select value that leaves a UARTE signal unconnected.
constexpr uint32_t PSEL_DISCONNECTED = 0xFFFFFFFFUL;

/// One character at the build's baud rate, in µs: how long tx_idle() waits after `ENDTX` (see the header).
constexpr uint32_t TX_CHAR_US = core::uart_char_time_us(ports::nrf52840::UART_BAUD, core::UART_8N1);

/// How long stop() waits for the receiver to stop, in µs.
constexpr uint32_t STOP_WAIT_US = 1000;

}  // namespace

PolledUart::PolledUart(ports::nrf52840::PinNumber rx_pin, ports::nrf52840::PinNumber tx_pin)
    : rx_pin_(rx_pin), tx_pin_(tx_pin), rx_(regs_, TX_CHAR_US) {}

void PolledUart::begin() {
  ports::nrf52840::configure_input_pullup(rx_pin_);
  ports::nrf52840::configure_output(tx_pin_, true);  // idle high, before the UARTE takes the pin

  UART->PSEL.RXD = rx_pin_;
  UART->PSEL.TXD = tx_pin_;
  UART->PSEL.CTS = PSEL_DISCONNECTED;
  UART->PSEL.RTS = PSEL_DISCONNECTED;
  UART->CONFIG = (UARTE_CONFIG_HWFC_Disabled << UARTE_CONFIG_HWFC_Pos) |
                 (UARTE_CONFIG_PARITY_Excluded << UARTE_CONFIG_PARITY_Pos);  // 8N1; one stop bit is the only choice
  UART->BAUDRATE = ports::nrf52840::baudrate_register(ports::nrf52840::UART_BAUD);

  // The application's byte counter (uarte_rx_counter.h), before the receiver starts, so no byte is missed.
  ports::nrf52840::start_rx_counter(UART);

  UART->ENABLE = UARTE_ENABLE_ENABLE_Enabled;
  tx_gate_.arm(clock_now_us(), core::tx_idle_gap_us(ports::nrf52840::UART_BAUD));  // the pin is the UARTE's from here
  UART->EVENTS_RXDRDY = 0;
  UART->EVENTS_ENDTX = 0;
  UART->EVENTS_ENDRX = 0;
  UART->EVENTS_RXSTARTED = 0;
  UART->INTENCLR = ~0UL;            // polled: no event raises an interrupt
  UART->ERRORSRC = UART->ERRORSRC;  // write 1 to clear
  rx_.begin();
}

// === The register seam of PolledReceiver ===

void UarteRegs::start(uint8_t *first, size_t size) {
  UART->RXD.PTR = reinterpret_cast<uint32_t>(first);
  UART->RXD.MAXCNT = size;
  UART->SHORTS = UARTE_SHORTS_ENDRX_STARTRX_Msk;  // continue into the next buffer with no gap
  UART->TASKS_STARTRX = 1;
}

void UarteRegs::set_next(uint8_t *buffer, size_t size) {
  // The pointer is double-buffered: this value is taken by the next STARTRX, the shortcut at ENDRX.
  UART->RXD.PTR = reinterpret_cast<uint32_t>(buffer);
  UART->RXD.MAXCNT = size;
}

uint32_t UarteRegs::read_count() { return ports::nrf52840::read_rx_count(); }

uint32_t UarteRegs::now_us() { return clock_now_us(); }

bool UarteRegs::take_overrun() {
  const uint32_t flags = UART->ERRORSRC;
  if (flags == 0)
    return false;
  UART->ERRORSRC = flags;  // write 1 to clear; framing and break errors only fail a frame's CRC
  return (flags & UARTE_ERRORSRC_OVERRUN_Msk) != 0;
}

bool UarteRegs::take_endrx(uint32_t &count_at_end, size_t &amount) {
  if (UART->EVENTS_ENDRX == 0)
    return false;
  UART->EVENTS_ENDRX = 0;
  count_at_end = ports::nrf52840::rx_count_at_buffer_end();
  amount = UART->RXD.AMOUNT;
  return true;
}

bool UarteRegs::take_rxstarted() {
  if (UART->EVENTS_RXSTARTED == 0)
    return false;
  UART->EVENTS_RXSTARTED = 0;
  return true;
}

void PolledUart::stop() {
  UART->SHORTS = 0;  // no restart after the buffer that ends with the stop
  UART->EVENTS_RXTO = 0;
  UART->EVENTS_TXSTOPPED = 0;
  UART->TASKS_STOPRX = 1;
  // The transmitter stays started after ENDTX until STOPTX; the UARTE is disabled only with both halves stopped, as the
  // product specification asks.
  UART->TASKS_STOPTX = 1;
  // RXTO says the receiver has stopped, so no DMA writes into RAM any more; TXSTOPPED says the same of the transmitter.
  // The wait is bounded: a loader that cannot hand over because a flag never rises would hang for good, and one
  // millisecond is many character times.
  const uint32_t start_us = clock_now_us();
  while ((UART->EVENTS_RXTO == 0 || UART->EVENTS_TXSTOPPED == 0) &&
         core::elapsed_us(start_us, clock_now_us()) < STOP_WAIT_US) {
  }
  UART->ENABLE = UARTE_ENABLE_ENABLE_Disabled;
  UART->EVENTS_RXTO = 0;
  UART->EVENTS_TXSTOPPED = 0;
  // The counter and its PPI channels are the application's to set up again (start_rx_counter()).
  ports::nrf52840::stop_rx_counter();
}

size_t PolledUart::read(uint8_t *buffer, size_t capacity) { return rx_.read(buffer, capacity); }

size_t PolledUart::write(const uint8_t *data, size_t length) {
  if (tx_busy_ && UART->EVENTS_ENDTX == 0)
    return 0;
  if (!tx_gate_.open(clock_now_us()))
    return 0;  // the line has not yet been idle for two character times since begin() (spec §2.2)
  const size_t accepted = std::min(length, TX_CAPACITY);
  if (accepted == 0)
    return 0;
  std::memcpy(tx_buffer_, data, accepted);
  UART->EVENTS_ENDTX = 0;
  UART->TXD.PTR = reinterpret_cast<uint32_t>(tx_buffer_);
  UART->TXD.MAXCNT = accepted;
  UART->TASKS_STARTTX = 1;
  tx_busy_ = true;
  endtx_seen_ = false;
  return accepted;
}

bool PolledUart::tx_idle() const {
  if (!tx_busy_)
    return true;
  if (UART->EVENTS_ENDTX == 0)
    return false;
  if (!endtx_seen_) {
    endtx_seen_ = true;
    endtx_seen_us_ = clock_now_us();
  }
  if (core::elapsed_us(endtx_seen_us_, clock_now_us()) < TX_CHAR_US)
    return false;
  tx_busy_ = false;
  return true;
}

}  // namespace kite::loader
