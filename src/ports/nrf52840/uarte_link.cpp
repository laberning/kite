/// @file uarte_link.cpp
/// @brief UARTE1 with EasyDMA double-buffered reception, a flush on idle and DMA transmission.
/// @ingroup kite_ports

#include "ports/nrf52840/uarte_link.h"

#include "core/time.h"
#include "ports/nrf52840/peripherals.h"

#include <Arduino.h>

#include <algorithm>
#include <cstring>

namespace kite::ports::nrf52840 {

namespace {

/// The instance Kite owns (see Allocation); UARTE0 belongs to the Adafruit core's `Serial1`.
NRF_UARTE_Type *const UART = NRF_UARTE1;

/// Pin select value that leaves a UARTE signal unconnected.
constexpr uint32_t PSEL_DISCONNECTED = 0xFFFFFFFFUL;

/// The UARTE `BAUDRATE` register value for @p baud: the rates the chip offers that a bench adapter can send.
/// An unsupported rate is a compile error, never a silent fallback.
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
static_assert(baudrate_register(UarteLink::BAUD) != 0,
              "KITE_UART_BAUD must be 115200, 230400, 460800, 921600 or 1000000");

/// The link whose handler UARTE1_IRQHandler runs; set by begin().
UarteLink *active_link = nullptr;

}  // namespace

void UarteLink::begin() {
  configure_input_pullup(rx_pin_);
  configure_output(tx_pin_, true);  // idle high, before the UARTE takes the pin

  UART->PSEL.RXD = rx_pin_;
  UART->PSEL.TXD = tx_pin_;
  UART->PSEL.CTS = PSEL_DISCONNECTED;
  UART->PSEL.RTS = PSEL_DISCONNECTED;
  UART->CONFIG = (UARTE_CONFIG_HWFC_Disabled << UARTE_CONFIG_HWFC_Pos) |
                 (UARTE_CONFIG_PARITY_Excluded << UARTE_CONFIG_PARITY_Pos);  // 8N1; one stop bit is the only choice
  UART->BAUDRATE = baudrate_register(BAUD);
  UART->ENABLE = UARTE_ENABLE_ENABLE_Enabled;

  UART->EVENTS_RXDRDY = 0;
  UART->EVENTS_ENDTX = 0;
  UART->INTENCLR = ~0UL;
  UART->INTENSET = UARTE_INTENSET_RXSTARTED_Msk | UARTE_INTENSET_ENDRX_Msk | UARTE_INTENSET_RXTO_Msk;

  active_link = this;
  NVIC_SetPriority(UARTE1_IRQn, Allocation::UARTE_PRIORITY);
  NVIC_ClearPendingIRQ(UARTE1_IRQn);
  NVIC_EnableIRQ(UARTE1_IRQn);

  filling_ = 0;
  start_receiver_();
}

void UarteLink::start_receiver_() {
  UART->EVENTS_ENDRX = 0;
  UART->EVENTS_RXTO = 0;
  UART->RXD.PTR = reinterpret_cast<uint32_t>(rx_buffers_[filling_]);
  UART->RXD.MAXCNT = RX_CHUNK;
  UART->SHORTS = UARTE_SHORTS_ENDRX_STARTRX_Msk;  // continue into the next buffer with no gap
  UART->TASKS_STARTRX = 1;
}

void UarteLink::request_flush_() {
  flush_buffer_ = filling_;
  flush_endrx_expected_ = true;
  stopping_ = true;
  UART->SHORTS =
      0;  // the flushing ENDRX must not restart the receiver before the handler has moved to the other buffer
  bytes_pending_ = false;
  stop_us_ = clock_.now_us();
  UART->TASKS_STOPRX = 1;
}

void UarteLink::resume_after_flush_() {
  stopping_ = false;
  // The buffer that was filling still holds the bytes the flush wrote (or is about to); the receiver
  // goes on in the other one, so nothing it received is overwritten before the handler has copied it.
  filling_ = flush_buffer_ ^ 1U;
  start_receiver_();
}

size_t UarteLink::read(uint8_t *buffer, size_t capacity) {
  if (UART->EVENTS_RXDRDY != 0) {
    UART->EVENTS_RXDRDY = 0;
    bytes_pending_ = true;
    last_byte_us_ = clock_.now_us();
  } else if (bytes_pending_ && !stopping_ && static_cast<uint32_t>(clock_.now_us() - last_byte_us_) >= FLUSH_IDLE_US) {
    request_flush_();
  } else if (stopping_ && static_cast<uint32_t>(clock_.now_us() - stop_us_) >= STOP_TIMEOUT_US) {
    resume_after_flush_();  // RXTO never came: take the receiver back
  } else if (flush_endrx_expected_ && !stopping_ &&
             static_cast<uint32_t>(clock_.now_us() - stop_us_) >= STOP_TIMEOUT_US) {
    flush_endrx_expected_ =
        false;  // no ENDRX came for the flush (it had no bytes to report): a later ENDRX is a full buffer
  }
  return ring_.pop(buffer, capacity);
}

size_t UarteLink::write(const uint8_t *data, size_t length) {
  // The next transfer may start as soon as the previous one's last byte has been handed to the transmitter (ENDTX):
  // the stop-bit wait of tx_idle() is for the reboot drain only and never delays a transfer.
  if (tx_busy_ && UART->EVENTS_ENDTX == 0)
    return 0;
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

bool UarteLink::tx_idle() const {
  if (!tx_busy_)
    return true;
  if (UART->EVENTS_ENDTX == 0)
    return false;
  // ENDTX says the last byte was handed to the transmitter ("Last TX byte transmitted"); the local nRF52840
  // headers do not say that its stop bit has left the pin, and TXSTOPPED ("Transmitter stopped") carries no such
  // statement either. So one character time is waited from the moment ENDTX is first seen, which is never before
  // it happened, so the wait is at least one character after it.
  if (!endtx_seen_) {
    endtx_seen_ = true;
    endtx_seen_us_ = clock_.now_us();
  }
  if (core::elapsed_us(endtx_seen_us_, clock_.now_us()) < TX_CHAR_US)
    return false;
  // Latched until the next write(): the 32-bit difference from a stale endtx_seen_us_ would otherwise fall below
  // TX_CHAR_US again once per wrap of the clock (about 71 minutes) on a link that sends nothing more.
  tx_busy_ = false;
  return true;
}

void UarteLink::handle_interrupt_() {
  // ENDRX before RXSTARTED: when both are pending the buffer that ended must be emptied and
  // `filling_` advanced before the free buffer for the next transfer is chosen.
  if (UART->EVENTS_ENDRX != 0) {
    UART->EVENTS_ENDRX = 0;
    if (flush_endrx_expected_) {
      // The end of the transfer a flush stopped: its bytes are in the buffer the flush started from,
      // whether RXTO came before this or comes after.
      flush_endrx_expected_ = false;
      ring_.push(rx_buffers_[flush_buffer_], UART->RXD.AMOUNT);
    } else {
      ring_.push(rx_buffers_[filling_], UART->RXD.AMOUNT);
      filling_ = filling_ ^ 1U;
    }
  }
  if (UART->EVENTS_RXSTARTED != 0) {
    UART->EVENTS_RXSTARTED = 0;
    // The pointer is double-buffered: this value is taken by the next STARTRX, the shortcut at ENDRX.
    UART->RXD.PTR = reinterpret_cast<uint32_t>(rx_buffers_[filling_ ^ 1U]);
    UART->RXD.MAXCNT = RX_CHUNK;
  }
  if (UART->EVENTS_RXTO != 0) {
    UART->EVENTS_RXTO = 0;
    if (stopping_)
      resume_after_flush_();
  }
  (void) UART->EVENTS_RXTO;  // read back so the cleared events are not seen again on return
}

void UarteLink::on_interrupt() {
  if (active_link != nullptr)
    active_link->handle_interrupt_();
}

}  // namespace kite::ports::nrf52840

extern "C" void UARTE1_IRQHandler() { kite::ports::nrf52840::UarteLink::on_interrupt(); }
