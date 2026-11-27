#pragma once

/// @file peripherals.h
/// @brief Which nRF52840 peripherals, timer channels, PPI channels and interrupt levels Kite uses,
/// next to what the Adafruit Arduino core uses, so the two never collide.
/// @ingroup kite_ports

#include <Arduino.h>  // brings in nrf.h

#include <cstdint>

namespace kite::ports::nrf52840 {

/// @brief The allocation, as found in the Adafruit nRF52 core 1.x (the `framework-arduinoadafruitnrf52`
/// package the build pins) with the SoftDevice never enabled.
///
/// - **RTC1** is the core's: the FreeRTOS tick (`port_cmsis_systick.c`). Kite never touches it.
/// - **TIMER2 `CC[0]`** is the bootloader's: it carries the bootloader version into `init()`, which
///   reads it once before `main()`. Kite stays off TIMER2.
/// - **USBD, CLOCK and POWER** are the core's: TinyUSB's CDC-ACM and the low-frequency clock.
/// - **UARTE0** is the core's, for `Serial1`: its interrupt handler is defined by the core, so Kite
///   never uses UARTE0 and never calls `Serial1.begin()`.
/// - **UARTE1** is Kite's: the Bridle UART link (`uarte_link.h`).
/// - **TIMER1** is Kite's: a counter of the UARTE1's received bytes (rx_counter_timer()). Neither TIMER0 nor TIMER1 has
///   a user in the core and its libraries (`cores/nRF5`, `libraries/`): the only references to a TIMER are TIMER2's
///   bootloader-version register in `wiring.c` and the unused `NRFX_TIMER*_ENABLED 0` / `NRFX_TIMERS_USED 0` in
///   `nrfx_config.h` and `nrfx_glue.h`; `Tone`, `Servo` and `HardwarePWM` use the PWM peripherals, the tick is RTC1,
///   and TinyUSB uses no timer. TIMER0 is the radio timer of the SoftDevice (never enabled here) and stays untouched;
///   Kite takes TIMER1, which no SoftDevice uses.
/// - **TIMER3** is Kite's: the 1 MHz `t_us` clock; its channels are ClockChannel. **TIMER4** is Kite's in a
///   development build only: the counter of the radio's transmit `END` events (end_counter_timer()).
/// - **RADIO** is Kite's: the 802.15.4 radio (`radio_802154.h`).
/// - **SPIM2** is Kite's on a board with an SX1262 (`spim_bus.h`), polled, with no interrupt. The core's
///   `SPI` uses SPIM3 and `Wire` TWIM0/1 (which share SPIM0/1's registers); Kite never calls either.
/// - **PPI channels 0-6** (0-7 in a development build) are Kite's, for the radio's timed starts and timestamp captures
///   (PpiChannel); **8 and 9** count the UARTE1's received bytes and time-stamp the end of its buffers. The core uses
///   none.
/// - **GPIOTE** is the core's (`attachInterrupt`, which takes the lowest free channel and owns the
///   interrupt vector). A board with an SX1262 claims the channel DIO1_GPIOTE_CHANNEL, the highest, by
///   configuring it before the core could, and uses its event flag only: no interrupt.
/// - **WDT**: unused, see ADR 0006.
///
/// Interrupt priorities (0 is highest; the chip has 8 levels): the FreeRTOS port masks levels 2 and
/// below through BASEPRI, so levels 0 and 1 are never delayed by it, and handlers there must not
/// call FreeRTOS. Kite keeps level 0 free, runs the RADIO and TIMER3 handlers at level 1 so a
/// strobe slot is never held up, and the UARTE1 handler at level 3. TinyUSB runs USBD at level 2 and
/// FreeRTOS keeps RTC1 and the other kernel interrupts at level 7.
struct Allocation {
  static constexpr uint8_t RADIO_PRIORITY = 1;  ///< NVIC level of the RADIO handler.
  static constexpr uint8_t TIMER_PRIORITY =
      1;  ///< NVIC level of the TIMER3 handler: the radio's level, so the two never preempt each other.
  static constexpr uint8_t UARTE_PRIORITY =
      3;  ///< NVIC level of the UARTE1 handler: below USBD, since its EasyDMA buffers cover the latency.
  static constexpr uint32_t DIO1_GPIOTE_CHANNEL = 7;  ///< The GPIOTE channel that watches the SX1262's DIO1.
};

/// The timer behind the `t_us` clock, the alarm and the radio's timed actions.
inline NRF_TIMER_Type *clock_timer() { return NRF_TIMER3; }

/// Development builds: the timer that counts the radio's `END` events during a transmission (TIMER4 in counter mode;
/// the Arduino core uses none of TIMER3 and TIMER4).
inline NRF_TIMER_Type *end_counter_timer() { return NRF_TIMER4; }

/// The timer that counts the bytes the UARTE1 receives (TIMER1 in counter mode, fed by PpiChannel::RXDRDY_COUNT); see
/// UarteLink for how the count is used.
inline NRF_TIMER_Type *rx_counter_timer() { return NRF_TIMER1; }

/// The capture/compare channels of the receive counter (`TIMER1`).
namespace RxCounterChannel {
static constexpr uint32_t READ = 0;  ///< Software capture: the main loop latches the count here and reads it back.
static constexpr uint32_t BUFFER_END = 1;  ///< Capture on the UARTE's `ENDRX`: the count at the end of a buffer.
}  // namespace RxCounterChannel

/// What each compare/capture channel of the clock timer (`TIMER3`, six channels) is for.
namespace ClockChannel {
static constexpr uint32_t READ = 0;   ///< Software capture: `now_us()` latches the counter here and reads it back.
static constexpr uint32_t ALARM = 1;  ///< Compare: the core's single alarm (`PlatformHal::call_at`).
static constexpr uint32_t TX_START =
    2;  ///< Compare: TXEN of a timed transmission, and in a clear-channel check the RSSI sample start before it.
static constexpr uint32_t SYNC = 3;  ///< Capture on the radio's ADDRESS event: a frame's SFD end, `rx_frame.t_sync_us`.
static constexpr uint32_t PHY_END =
    4;  ///< Capture on the radio's PHYEND event: the last bit of a frame on air, for `tx_done`.
static constexpr uint32_t CCA_RXEN = 5;  ///< Compare: RXEN of the receiver of a clear-channel check.
/// Capture on the radio's END event: the time the receiver finished a frame, for the check that the frame was not
/// overwritten (`models::nrf52840::rx_frame_overwritten()`). The same channel as CCA_RXEN: that compare is armed
/// only for a clear-channel check. `models::nrf52840::EndCaptureGate` is the only code that switches the capture or
/// writes the register: the capture is off from before the compare is written until it has fired or been cancelled.
static constexpr uint32_t RX_END = CCA_RXEN;
/// Capture on the SX1262's DIO1 edge, for the time of its events. The same channel as PHY_END: the two
/// radios are never active together (spec §1), and the 802.15.4 radio raises no PHYEND while it is idle.
static constexpr uint32_t DIO1 = PHY_END;
}  // namespace ClockChannel

/// The PPI channels Kite programs, each connecting one event to one task.
namespace PpiChannel {
static constexpr uint32_t TX_START = 0;  ///< `TIMER3.COMPARE[TX_START]` -> `RADIO.TXEN`.
static constexpr uint32_t SYNC = 1;      ///< `RADIO.ADDRESS` -> `TIMER3.CAPTURE[SYNC]`; always on.
static constexpr uint32_t PHY_END = 2;   ///< `RADIO.PHYEND` -> `TIMER3.CAPTURE[PHY_END]`; always on.
static constexpr uint32_t CCA_RXEN = 3;  ///< `TIMER3.COMPARE[CCA_RXEN]` -> `RADIO.RXEN`.
static constexpr uint32_t CCA_ED = 4;    ///< `TIMER3.COMPARE[TX_START]` -> `RADIO.EDSTART`.
static constexpr uint32_t DIO1 =
    5;  ///< `GPIOTE.EVENTS_IN[DIO1_GPIOTE_CHANNEL]` -> `TIMER3.CAPTURE[ClockChannel::DIO1]`.
static constexpr uint32_t RX_END = 6;  ///< `RADIO.END` -> `TIMER3.CAPTURE[ClockChannel::RX_END]`; on while receiving.
/// `RADIO.END` -> `END_COUNTER.COUNT` (development builds): counts every `END` event of the radio; on from start-up.
static constexpr uint32_t TX_END_COUNT = 7;
static constexpr uint32_t RXDRDY_COUNT =
    8;  ///< `UARTE1.RXDRDY` -> `TIMER1.COUNT`; always on: counts every received byte.
static constexpr uint32_t RX_BUFFER_END =
    9;  ///< `UARTE1.ENDRX` -> `TIMER1.CAPTURE[RxCounterChannel::BUFFER_END]`; always on.
}  // namespace PpiChannel

/// Connects @p event to @p task through PPI channel @p channel; the channel is enabled separately (`NRF_PPI->CHENSET`).
template<class Event, class Task> void ppi_connect(uint32_t channel, const Event &event, const Task &task) {
  NRF_PPI->CH[channel].EEP = reinterpret_cast<uint32_t>(&event);
  NRF_PPI->CH[channel].TEP = reinterpret_cast<uint32_t>(&task);
}

}  // namespace kite::ports::nrf52840
