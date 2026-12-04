#pragma once

/// @file uarte_rx_counter.h
/// @brief The hardware count of the bytes UARTE1 receives: TIMER1 in counter mode, fed by `RXDRDY` and captured at
/// every `ENDRX` through PPI. The application's link and the loader's link both set it up and read it here.
/// @ingroup kite_ports

#include "ports/nrf52840/peripherals.h"

#include <nrf.h>

#include <atomic>
#include <cstdint>

namespace kite::ports::nrf52840 {

/// Starts the counter of @p uart's received bytes from 0: every `RXDRDY` counts (PpiChannel::RXDRDY_COUNT) and the
/// count is latched at every `ENDRX` (PpiChannel::RX_BUFFER_END), both by hardware, so no interrupt or poll latency
/// enters either. Called before the receiver starts, so no byte is missed. Sets every register it relies on, whatever
/// an earlier image left in them.
inline void start_rx_counter(NRF_UARTE_Type *uart) {
  NRF_TIMER_Type *const counter = rx_counter_timer();
  counter->TASKS_STOP = 1;
  counter->MODE = TIMER_MODE_MODE_Counter;
  counter->BITMODE = TIMER_BITMODE_BITMODE_32Bit;
  counter->TASKS_CLEAR = 1;
  counter->TASKS_START = 1;
  ppi_connect(PpiChannel::RXDRDY_COUNT, uart->EVENTS_RXDRDY, counter->TASKS_COUNT);
  ppi_connect(PpiChannel::RX_BUFFER_END, uart->EVENTS_ENDRX, counter->TASKS_CAPTURE[RxCounterChannel::BUFFER_END]);
  NRF_PPI->CHENSET = (1UL << PpiChannel::RXDRDY_COUNT) | (1UL << PpiChannel::RX_BUFFER_END);
}

/// Disables the counter's PPI channels and stops and clears the counter.
inline void stop_rx_counter() {
  NRF_PPI->CHENCLR = (1UL << PpiChannel::RXDRDY_COUNT) | (1UL << PpiChannel::RX_BUFFER_END);
  rx_counter_timer()->TASKS_STOP = 1;
  rx_counter_timer()->TASKS_CLEAR = 1;
}

/// The live count of received bytes, latched and read.
inline uint32_t read_rx_count() {
  NRF_TIMER_Type *const counter = rx_counter_timer();
  counter->TASKS_CAPTURE[RxCounterChannel::READ] = 1;
  const uint32_t count = counter->CC[RxCounterChannel::READ];
  // The bytes the count vouches for are written by the DMA, which the compiler cannot see: no read of a buffer may move
  // before the count was read.
  std::atomic_signal_fence(std::memory_order_seq_cst);
  return count;
}

/// The count latched at the last `ENDRX`: the count at the end of the buffer that ended last.
inline uint32_t rx_count_at_buffer_end() { return rx_counter_timer()->CC[RxCounterChannel::BUFFER_END]; }

}  // namespace kite::ports::nrf52840
