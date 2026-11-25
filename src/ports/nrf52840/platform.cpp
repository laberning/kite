/// @file platform.cpp
/// @brief The nRF52840 platform: TIMER3 as the `t_us` clock and alarm, interrupt masking, reset
/// services.
/// @ingroup kite_ports

#include "ports/nrf52840/peripherals.h"
#include "ports/nrf52840/platform.h"

#include "models/nrf52840_802154.h"

#include <Arduino.h>

#include <algorithm>

namespace kite::ports::nrf52840 {

namespace {

/// The timer behind the clock and the alarm; see Allocation for who else uses what.
NRF_TIMER_Type *const CLOCK = clock_timer();

constexpr uint32_t CLOCK_READ_CHANNEL = ClockChannel::READ;        ///< Where now_us() latches the counter.
constexpr uint32_t ALARM_CHANNEL = ClockChannel::ALARM;            ///< The alarm's compare value.
constexpr uint32_t ALARM_INTERRUPT = TIMER_INTENSET_COMPARE1_Msk;  ///< The alarm channel's interrupt bit.

/// NVIC enable bits of the interrupts that call into the core (both are below 32, so `ISER[0]`).
constexpr uint32_t CORE_IRQ_MASK = (1UL << RADIO_IRQn) | (1UL << TIMER3_IRQn);

/// The `BASEPRI` a critical section raises to: it masks every interrupt at FreeRTOS's levels and
/// below (USBD, the UART, the kernel's tick and PendSV), so the scheduler cannot switch tasks, and
/// the USB task cannot run, while the RADIO and TIMER3 interrupts are off. Without it, a section
/// that the scheduler preempts keeps the radio masked for as long as the other task runs, tens to
/// hundreds of µs. Level 2 is the FreeRTOS port's `configMAX_SYSCALL_INTERRUPT_PRIORITY`.
constexpr uint32_t BASEPRI_LEVEL = 2;
/// @ref BASEPRI_LEVEL as the register holds it: the chip implements only the top `__NVIC_PRIO_BITS` bits.
constexpr uint32_t BASEPRI_VALUE = BASEPRI_LEVEL << (8 - __NVIC_PRIO_BITS);

/// Where enter_critical() keeps the previous `BASEPRI` inside its token, above the NVIC enable bits
/// (the RADIO and TIMER3 interrupts are numbers 1 and 26).
constexpr uint32_t TOKEN_BASEPRI_SHIFT = 8;

// The alarm state is shared by the main loop (call_at) and the TIMER3 handler; every call from the
// main loop runs inside the core's critical section, which masks that handler, and the handler
// itself cannot be preempted by the radio's (same priority).
hal::AlarmFn alarm_fn = nullptr;  ///< What to call when the alarm is due; null when not armed.
void *alarm_context = nullptr;    ///< Argument for alarm_fn.

/// The difference `a - b` of two `t_us` readings as a signed number: positive when @p a is later,
/// valid while they are less than 2^31 µs apart.
int32_t signed_difference(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b); }

}  // namespace

void Nrf52840Platform::begin() {
  reset_cause_ = models::nrf52840::reset_cause_from_resetreas(readResetReason());
  // Not stopped first: the timer is off after a reset, and errata 78 says a STOP leaves it drawing
  // current (SHUTDOWN is the fix); it is never stopped once running.
  CLOCK->TASKS_CLEAR = 1;
  CLOCK->MODE = TIMER_MODE_MODE_Timer;
  CLOCK->BITMODE = TIMER_BITMODE_BITMODE_32Bit;
  CLOCK->PRESCALER = 4;  // 16 MHz / 2^4: one count per µs
  CLOCK->INTENCLR = ~0UL;
  CLOCK->EVENTS_COMPARE[ALARM_CHANNEL] = 0;
  NVIC_SetPriority(TIMER3_IRQn, Allocation::TIMER_PRIORITY);
  NVIC_ClearPendingIRQ(TIMER3_IRQn);
  NVIC_EnableIRQ(TIMER3_IRQn);
  CLOCK->TASKS_START = 1;
}

uint32_t Nrf52840Platform::now_us() {
  // The task writes the counter into CC[0]; an interrupt that latches again in between only
  // returns a later reading, which is still correct.
  CLOCK->TASKS_CAPTURE[CLOCK_READ_CHANNEL] = 1;
  return CLOCK->CC[CLOCK_READ_CHANNEL];
}

uint32_t Nrf52840Platform::uptime_ms() { return millis(); }

void Nrf52840Platform::call_at(uint32_t at_us, hal::AlarmFn fn, void *context) {
  alarm_fn = fn;
  alarm_context = context;
  CLOCK->INTENCLR = ALARM_INTERRUPT;
  CLOCK->EVENTS_COMPARE[ALARM_CHANNEL] = 0;
  if (signed_difference(at_us, now_us()) >= static_cast<int32_t>(ALARM_MIN_AHEAD_US)) {
    CLOCK->CC[ALARM_CHANNEL] = at_us;
    CLOCK->INTENSET = ALARM_INTERRUPT;
    // The counter may have passed the value while it was being written, and a compare only fires
    // on equality: pend the handler, which finds the alarm armed and runs it. If the compare does
    // fire as well, the second entry finds nothing armed.
    if (signed_difference(at_us, now_us()) < static_cast<int32_t>(ALARM_MIN_AHEAD_US))
      NVIC_SetPendingIRQ(TIMER3_IRQn);
  } else {
    NVIC_SetPendingIRQ(TIMER3_IRQn);
  }
}

void Nrf52840Platform::cancel_call() {
  CLOCK->INTENCLR = ALARM_INTERRUPT;
  CLOCK->EVENTS_COMPARE[ALARM_CHANNEL] = 0;
  alarm_fn = nullptr;
}

#ifdef KITE_DEV
core::LongestSpan Nrf52840Platform::timer3_span_;
#endif

void Nrf52840Platform::on_timer_interrupt() {
#ifdef KITE_DEV
  CLOCK->TASKS_CAPTURE[CLOCK_READ_CHANNEL] = 1;  // the entry time; now_us() is not static
  const uint32_t entry_us = CLOCK->CC[CLOCK_READ_CHANNEL];
#endif
  CLOCK->INTENCLR = ALARM_INTERRUPT;
  CLOCK->EVENTS_COMPARE[ALARM_CHANNEL] = 0;
  (void) CLOCK->EVENTS_COMPARE[ALARM_CHANNEL];  // read back so the cleared event is not seen again on return
  const hal::AlarmFn fn = alarm_fn;
  alarm_fn = nullptr;  // before the call: fn may arm the next alarm
  if (fn != nullptr)
    fn(alarm_context);
#ifdef KITE_DEV
  CLOCK->TASKS_CAPTURE[CLOCK_READ_CHANNEL] = 1;
  timer3_span_.record(entry_us, CLOCK->CC[CLOCK_READ_CHANNEL], reinterpret_cast<uintptr_t>(fn));
#endif
}

void Nrf52840Platform::soft_reset() { NVIC_SystemReset(); }

void Nrf52840Platform::enter_bootloader() { enterUf2Dfu(); }

uint32_t Nrf52840Platform::enter_critical() {
  const uint32_t basepri = __get_BASEPRI();
  if (basepri == 0 || basepri > BASEPRI_VALUE)  // a nested call finds it raised already; never lower it
    __set_BASEPRI(BASEPRI_VALUE);
  const uint32_t enabled = NVIC->ISER[0] & CORE_IRQ_MASK;
  NVIC->ICER[0] = enabled;
  __DSB();
  __ISB();
#ifdef KITE_DEV
  if (enabled != 0)  // a nested call finds the interrupts already masked and starts no new section
  {
    critical_entry_us_ = now_us();
    critical_entry_pc_ = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
  }
#endif
  return enabled | (basepri << TOKEN_BASEPRI_SHIFT);
}

void Nrf52840Platform::exit_critical(uint32_t token) {
#ifdef KITE_DEV
  if ((token & CORE_IRQ_MASK) != 0) {
    const auto held_us = static_cast<uint32_t>(now_us() - critical_entry_us_);
    if (held_us > critical_max_us_) {
      critical_max_us_ = held_us;
      critical_max_entry_ = critical_entry_pc_;
      critical_max_exit_ = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    }
  }
#endif
  NVIC->ISER[0] = token & CORE_IRQ_MASK;
  __set_BASEPRI(token >> TOKEN_BASEPRI_SHIFT);
}

}  // namespace kite::ports::nrf52840

extern "C" void TIMER3_IRQHandler() { kite::ports::nrf52840::Nrf52840Platform::on_timer_interrupt(); }
