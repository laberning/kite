/// @file spim_bus.cpp
/// @brief The SX126x bus on the nRF52840 (see the header).
/// @ingroup kite_ports

#include "ports/nrf52840/spim_bus.h"

#include <Arduino.h>

#include "core/bounded_wait.h"
#include "models/nrf52840_spim.h"
#include "ports/nrf52840/peripherals.h"

#include <cstring>

namespace kite::ports::nrf52840 {

namespace {

/// How long BUSY may stay high before the chip counts as not answering, in µs. The slowest command of the
/// chip (a full calibration) keeps BUSY high for about 4 ms, and the TCXO start-up for the delay the port
/// asked for (up to 50 ms); this is well past that.
constexpr uint32_t BUSY_TIMEOUT_US = 200000;
/// How long RESET is held low, in µs: the chip needs 100 µs (datasheet "Reset").
constexpr uint32_t RESET_PULSE_US = 200;
/// The longest frame the bus carries: a full `WriteBuffer`/`ReadBuffer` and its header.
constexpr size_t MAX_FRAME = 160;
/// The PSEL value of an unconnected SPIM signal.
constexpr uint32_t PSEL_DISCONNECTED = 0xFFFFFFFFUL;
/// Frequency selection of SPIM: 8 MHz (the chip allows 16; 8 keeps the wires forgiving).
constexpr uint32_t SPIM_FREQUENCY = SPIM_FREQUENCY_FREQUENCY_M8;
/// The `SCK` rate SPIM_FREQUENCY selects, in Hz: what the bound of the wait for `END` is derived from.
constexpr uint32_t SPIM_CLOCK_HZ = 8000000;
/// The longest the wait for `END` lasts, in µs: the transfer time of the longest frame (MAX_FRAME bytes) at
/// SPIM_CLOCK_HZ (160 µs) and a margin for the start and for interrupts (see models::nrf52840::spim_wait_limit_us()),
/// 1160 µs in all. A SPIM that has not ended by then is stuck and the transfer fails.
constexpr uint32_t SPIM_END_LIMIT_US = models::nrf52840::spim_wait_limit_us(MAX_FRAME, SPIM_CLOCK_HZ);
/// How long after NSS is released the chip may still show the old BUSY level, in µs: the datasheet's
/// 600 ns, rounded up to what `delayMicroseconds()` can do.
constexpr uint32_t BUSY_RISE_US = 2;

/// The SPI master this port owns (ADR 0009; `peripherals.h` lists the allocation).
NRF_SPIM_Type *spim() { return NRF_SPIM2; }
/// The GPIOTE block whose event flag latches the DIO1 edge.
NRF_GPIOTE_Type *gpiote() { return NRF_GPIOTE; }

/// The value of a PSEL register for @p pin: pin number in bits 4:0 and the port in bit 5.
uint32_t psel(PinNumber pin) { return static_cast<uint32_t>(pin); }

bool read(PinNumber pin) { return (port_of(pin)->IN >> bit_of(pin)) & 1U; }

/// Makes @p pin a plain input without a pull.
void configure_input(PinNumber pin) {
  port_of(pin)->PIN_CNF[bit_of(pin)] =
      (GPIO_PIN_CNF_DIR_Input << GPIO_PIN_CNF_DIR_Pos) | (GPIO_PIN_CNF_INPUT_Connect << GPIO_PIN_CNF_INPUT_Pos);
}

uint8_t tx_buffer[MAX_FRAME];  ///< What EasyDMA reads: RAM, whatever the caller's array was.
uint8_t rx_buffer[MAX_FRAME];  ///< What EasyDMA writes.

}  // namespace

void SpimBus::begin() {
  configure_output(pins_.nss, true);
  configure_output(pins_.reset, true);
  configure_output(pins_.rx_en, false);
  configure_input(pins_.busy);
  configure_input(pins_.dio1);
  configure_output(pins_.sck, false);
  configure_output(pins_.mosi, false);
  configure_input(pins_.miso);

  NRF_SPIM_Type *s = spim();
  s->ENABLE = SPIM_ENABLE_ENABLE_Disabled;
  s->PSEL.SCK = psel(pins_.sck);
  s->PSEL.MOSI = psel(pins_.mosi);
  s->PSEL.MISO = psel(pins_.miso);
  s->PSEL.CSN = PSEL_DISCONNECTED;
  s->FREQUENCY = SPIM_FREQUENCY;
  s->CONFIG = 0;  // MSB first, clock idle low, sample on the leading edge: the chip's mode 0
  s->ORC = 0;
  s->INTENCLR = 0xFFFFFFFFUL;  // polled: SPIM2's interrupt vector is shared with other users
  s->ENABLE = SPIM_ENABLE_ENABLE_Enabled;

  // DIO1 -> GPIOTE event -> PPI -> TIMER3 capture. The channel is claimed by writing its CONFIG: the core's
  // attachInterrupt() takes the lowest free channel, and this one is no longer free (see peripherals.h).
  gpiote()->CONFIG[Allocation::DIO1_GPIOTE_CHANNEL] =
      (GPIOTE_CONFIG_MODE_Event << GPIOTE_CONFIG_MODE_Pos) |
      (static_cast<uint32_t>(bit_of(pins_.dio1)) << GPIOTE_CONFIG_PSEL_Pos) |
      (static_cast<uint32_t>(pins_.dio1 / PINS_PER_PORT) << GPIOTE_CONFIG_PORT_Pos) |
      (GPIOTE_CONFIG_POLARITY_LoToHi << GPIOTE_CONFIG_POLARITY_Pos);
  gpiote()->EVENTS_IN[Allocation::DIO1_GPIOTE_CHANNEL] = 0;
  NRF_PPI->CH[PpiChannel::DIO1].EEP = reinterpret_cast<uint32_t>(&gpiote()->EVENTS_IN[Allocation::DIO1_GPIOTE_CHANNEL]);
  NRF_PPI->CH[PpiChannel::DIO1].TEP = reinterpret_cast<uint32_t>(&clock_timer()->TASKS_CAPTURE[ClockChannel::DIO1]);
  NRF_PPI->CHENSET = 1UL << PpiChannel::DIO1;
}

bool SpimBus::wait_busy_(bool level) const {
  return core::wait_for([this, level] { return read(pins_.busy) == level; }, BUSY_TIMEOUT_US, [] { return micros(); });
}

bool SpimBus::transfer(const uint8_t *tx, uint8_t *rx, size_t len) {
  if (len == 0 || len > MAX_FRAME || !wait_busy_(false))
    return false;
  std::memcpy(tx_buffer, tx, len);
  NRF_SPIM_Type *s = spim();
  write(pins_.nss, false);
  s->TXD.PTR = reinterpret_cast<uint32_t>(tx_buffer);
  s->TXD.MAXCNT = len;
  s->RXD.PTR = reinterpret_cast<uint32_t>(rx_buffer);
  s->RXD.MAXCNT = len;
  s->EVENTS_END = 0;
  s->TASKS_START = 1;
  const bool ended = core::wait_for([s] { return s->EVENTS_END != 0; }, SPIM_END_LIMIT_US, [] { return micros(); });
  if (!ended) {
    // A stuck SPIM must not hold the main loop for ever: stop it, give the chip its select back and fail the transfer,
    // which the port reports as a radio fault. The wait for the stop is bounded the same way; its result is not
    // needed, since the port stops using the chip after a fault.
    s->EVENTS_STOPPED = 0;
    s->TASKS_STOP = 1;
    core::wait_for([s] { return s->EVENTS_STOPPED != 0; }, SPIM_END_LIMIT_US, [] { return micros(); });
    write(pins_.nss, true);
    return false;
  }
  write(pins_.nss, true);
  if (rx != nullptr)
    std::memcpy(rx, rx_buffer, len);
  delayMicroseconds(BUSY_RISE_US);  // let BUSY rise before the next frame looks at it
  return true;
}

bool SpimBus::reset_chip() {
  write(pins_.reset, false);
  delayMicroseconds(RESET_PULSE_US);
  write(pins_.reset, true);
  delayMicroseconds(BUSY_RISE_US);
  return wait_busy_(false);
}

void SpimBus::set_rx_enable(bool on) { write(pins_.rx_en, on); }

bool SpimBus::take_dio1_edge(uint32_t &t_us) {
  if (gpiote()->EVENTS_IN[Allocation::DIO1_GPIOTE_CHANNEL] == 0)
    return false;
  gpiote()->EVENTS_IN[Allocation::DIO1_GPIOTE_CHANNEL] = 0;
  t_us = clock_timer()->CC[ClockChannel::DIO1];
  return true;
}

bool SpimBus::dio1_edge_pending() const { return gpiote()->EVENTS_IN[Allocation::DIO1_GPIOTE_CHANNEL] != 0; }

void SpimBus::delay_us(uint32_t us) {
  if (us >= 1000)
    delay(us / 1000);
  delayMicroseconds(us % 1000);
}

}  // namespace kite::ports::nrf52840
