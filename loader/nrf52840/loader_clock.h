#pragma once

/// @file loader_clock.h
/// @brief The loader's time: the 32 MHz crystal oscillator (HFXO) and a 1 MHz free-running counter on TIMER0.
/// @ingroup kite_loader
///
/// The loader needs time for one thing: to know that the last stop bit of a reply has left the pin before it starts the
/// application (PolledUart::tx_idle()). The crystal is started because the UARTE's baud rate is derived from the
/// high-frequency clock, and the internal oscillator it falls back to is less exact than a bench adapter wants at
/// 1 Mbaud. TIMER0 is the SoftDevice's radio timer and the Adafruit bootloader does not use it; the application
/// takes TIMER1, TIMER3 and TIMER4 (`src/ports/nrf52840/peripherals.h`), so TIMER0 is free here and stopped again
/// before the hand-over.

#include <nrf.h>

#include <cstdint>

namespace kite::loader {

/// How often clock_begin() reads the crystal's start event before it goes on without it. The crystal starts within
/// about a millisecond (nRF52840 product specification, HFXO start-up time); this many reads take tens of ms at 64 MHz.
/// The loader never waits for a flag without end: a crystal that does not start leaves the UART on the internal
/// oscillator, less exact but still a link.
static constexpr uint32_t kHfxoStartPolls = 1000000;

/// Starts the crystal oscillator and waits until it runs (bounded, see kHfxoStartPolls), then starts TIMER0 as a
/// free-running counter of µs.
inline void clock_begin() {
  NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
  NRF_CLOCK->TASKS_HFCLKSTART = 1;
  for (uint32_t poll = 0; poll < kHfxoStartPolls && NRF_CLOCK->EVENTS_HFCLKSTARTED == 0; ++poll) {
  }
  NRF_TIMER0->TASKS_STOP = 1;
  NRF_TIMER0->MODE = TIMER_MODE_MODE_Timer;
  NRF_TIMER0->BITMODE = TIMER_BITMODE_BITMODE_32Bit;
  NRF_TIMER0->PRESCALER = 4;  // the timer's 16 MHz base clock / 2^4: one count per µs
  NRF_TIMER0->TASKS_CLEAR = 1;
  NRF_TIMER0->TASKS_START = 1;
}

/// The counter's value in µs; wraps at 2^32 (compare readings with core::elapsed_us()).
inline uint32_t clock_now_us() {
  NRF_TIMER0->TASKS_CAPTURE[0] = 1;
  return NRF_TIMER0->CC[0];
}

/// Stops TIMER0 and clears it, so the application finds it as after a reset. The crystal keeps running: the
/// application's start-up asks for it again, which is harmless.
inline void clock_end() {
  NRF_TIMER0->TASKS_STOP = 1;
  NRF_TIMER0->TASKS_CLEAR = 1;
}

}  // namespace kite::loader
