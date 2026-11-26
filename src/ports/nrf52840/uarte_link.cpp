/// @file uarte_link.cpp
/// @brief UARTE1 with EasyDMA double-buffered reception that is never stopped, partial hand-over by a hardware byte
/// count, and DMA transmission.
/// @ingroup kite_ports

#include "ports/nrf52840/uarte_link.h"

#include "core/time.h"
#include "ports/nrf52840/peripherals.h"

#include <Arduino.h>

#include <algorithm>
#include <atomic>
#include <cstring>

namespace kite::ports::nrf52840 {

using models::nrf52840::UARTE_RX_CHUNK;

namespace {

/// The instance Kite owns (see Allocation); UARTE0 belongs to the Adafruit core's `Serial1`.
NRF_UARTE_Type *const UART = NRF_UARTE1;

/// The counter of received bytes (see Allocation).
NRF_TIMER_Type *const rx_counter = rx_counter_timer();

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

  // The byte counter: every RXDRDY counts, and the count is latched at every ENDRX, both by hardware (PPI), so no
  // interrupt latency enters either. Set up before the receiver starts, so no byte is missed.
  rx_counter->TASKS_STOP = 1;
  rx_counter->MODE = TIMER_MODE_MODE_Counter;
  rx_counter->BITMODE = TIMER_BITMODE_BITMODE_32Bit;
  rx_counter->TASKS_CLEAR = 1;
  rx_counter->TASKS_START = 1;
  ppi_connect(PpiChannel::RXDRDY_COUNT, UART->EVENTS_RXDRDY, rx_counter->TASKS_COUNT);
  ppi_connect(PpiChannel::RX_BUFFER_END, UART->EVENTS_ENDRX, rx_counter->TASKS_CAPTURE[RxCounterChannel::BUFFER_END]);
  NRF_PPI->CHENSET = (1UL << PpiChannel::RXDRDY_COUNT) | (1UL << PpiChannel::RX_BUFFER_END);

  UART->ENABLE = UARTE_ENABLE_ENABLE_Enabled;

  UART->EVENTS_RXDRDY = 0;
  UART->EVENTS_ENDTX = 0;
  UART->EVENTS_ENDRX = 0;
  UART->EVENTS_RXSTARTED = 0;
  UART->ERRORSRC = UART->ERRORSRC;  // write 1 to clear
  UART->INTENCLR = ~0UL;
  UART->INTENSET = UARTE_INTENSET_RXSTARTED_Msk | UARTE_INTENSET_ENDRX_Msk;

  active_link = this;
  NVIC_SetPriority(UARTE1_IRQn, Allocation::UARTE_PRIORITY);
  NVIC_ClearPendingIRQ(UARTE1_IRQn);
  NVIC_EnableIRQ(UARTE1_IRQn);

  rx_.begin(read_count_());
  settle_.reset(read_count_(), clock_.now_us());
  UART->RXD.PTR = reinterpret_cast<uint32_t>(rx_.buffer(rx_.filling()));
  UART->RXD.MAXCNT = UARTE_RX_CHUNK;
  UART->SHORTS = UARTE_SHORTS_ENDRX_STARTRX_Msk;  // continue into the next buffer with no gap
  UART->TASKS_STARTRX = 1;
}

uint32_t UarteLink::read_count_() {
  rx_counter->TASKS_CAPTURE[RxCounterChannel::READ] = 1;
  const uint32_t count = rx_counter->CC[RxCounterChannel::READ];
  // The bytes the count vouches for are written by the DMA, which the compiler cannot see: no read of a buffer may move
  // before the count was read.
  std::atomic_signal_fence(std::memory_order_seq_cst);
  return count;
}

bool UarteLink::count_errors_() {
  const uint32_t flags = UART->ERRORSRC;
  if (flags == 0)
    return false;
  UART->ERRORSRC = flags;  // write 1 to clear
  if ((flags & UARTE_ERRORSRC_OVERRUN_Msk) != 0)
    errors_.overrun++;
  if ((flags & UARTE_ERRORSRC_FRAMING_Msk) != 0)
    errors_.framing++;
  if ((flags & UARTE_ERRORSRC_BREAK_Msk) != 0)
    errors_.brk++;
  return (flags & UARTE_ERRORSRC_OVERRUN_Msk) != 0;
}

size_t UarteLink::read(uint8_t *buffer, size_t capacity) {
  // The flags are read before the count is sampled: the flag of a byte that a sample counts is then seen no later than
  // the pass that hands that sample's bytes over.
  const bool overrun = count_errors_();
  // The count is read before the time is: the time stamp is then never earlier than the count it labels, so a sample
  // never looks older than it is.
  const uint32_t count = read_count_();
  const uint32_t settled = settle_.update(count, clock_.now_us());
  // The handler also pushes into the ring (the end of a buffer), so it is held off for the few µs of the hand-over. The
  // UARTE keeps receiving meanwhile, and its event waits for the interrupt to be enabled again.
  NVIC_DisableIRQ(UARTE1_IRQn);
  rx_.deliver_partial(settled, overrun);
  NVIC_EnableIRQ(UARTE1_IRQn);
  return rx_.read(buffer, capacity);
}

uint32_t UarteLink::take_rx_lost() {
  const uint32_t total = rx_.lost() + errors_.overrun + errors_.framing + errors_.brk;
  const uint32_t fresh = total - lost_reported_;
  lost_reported_ = total;
  return fresh;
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
  // ENDRX before RXSTARTED: when both are pending the buffer that ended must be handed over and the filling buffer
  // advanced before the free buffer for the next transfer is chosen.
  if (UART->EVENTS_ENDRX != 0) {
    UART->EVENTS_ENDRX = 0;
    rx_.buffer_ended(rx_counter->CC[RxCounterChannel::BUFFER_END], UART->RXD.AMOUNT);
  }
  if (UART->EVENTS_RXSTARTED != 0) {
    UART->EVENTS_RXSTARTED = 0;
    // The pointer is double-buffered: this value is taken by the next STARTRX, the shortcut at ENDRX.
    UART->RXD.PTR = reinterpret_cast<uint32_t>(rx_.buffer(rx_.next()));
    UART->RXD.MAXCNT = UARTE_RX_CHUNK;
  }
  (void) UART->EVENTS_RXSTARTED;  // read back so the cleared events are not seen again on return
}

void UarteLink::on_interrupt() {
  if (active_link != nullptr)
    active_link->handle_interrupt_();
}

}  // namespace kite::ports::nrf52840

extern "C" void UARTE1_IRQHandler() { kite::ports::nrf52840::UarteLink::on_interrupt(); }
