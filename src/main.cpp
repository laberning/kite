/// @file main.cpp
/// @brief The composition root: picks the board, builds the nRF52840 ports and wires them into the
/// core. The Arduino entry points call nothing else.
/// @ingroup kite_ports

#include <Arduino.h>

#include <cinttypes>
#include <cstdio>
// The core's USB CDC port (`Serial`) lives in its bundled TinyUSB library; naming the header is
// what makes PlatformIO's library finder link it.
#include <Adafruit_TinyUSB.h>

#include "core/critical_section.h"
#include "core/kite_core.h"
#include "models/nrf52840_802154.h"
#include "ports/nrf52840/gpio.h"
#include "ports/nrf52840/platform.h"
#include "ports/nrf52840/radio_802154.h"
#ifdef KITE_BOARD_XIAO_NRF52840_SX1262
#include "models/sx1262_gfsk.h"
#include "ports/nrf52840/spim_bus.h"
#include "ports/sx1262/radio_sx1262.h"
#endif
#include "ports/nrf52840/uarte_link.h"
#include "ports/nrf52840/usb_link.h"

#if defined(KITE_BOARD_ITSYBITSY_NRF52840)
#include "boards/itsybitsy_nrf52840.h"
#elif defined(KITE_BOARD_XIAO_NRF52840)
#include "boards/xiao_nrf52840.h"
#elif defined(KITE_BOARD_XIAO_NRF52840_SX1262)
#include "boards/xiao_nrf52840.h"  // the UART and the LED
#include "boards/xiao_nrf52840_sx1262.h"
#elif defined(KITE_BOARD_FEATHER_NRF52840)
#include "boards/feather_nrf52840.h"
#else
#error "no board selected: build through platformio.ini"
#endif

#ifndef KITE_FW_VERSION
#error "KITE_FW_VERSION is set by scripts/pio_version.py: build through platformio.ini"
#endif

namespace {

using namespace kite::ports::nrf52840;

#ifdef KITE_DEV
/// How often a development build reports its longest critical section, in µs (ADR 0005's 100 µs budget).
constexpr uint32_t CRITICAL_REPORT_PERIOD_US = 5000000;
#endif

/// Half a period of the LED's blink while no host has sent a command yet, in µs.
constexpr uint32_t BLINK_HALF_PERIOD_US = 500000;

// The objects live for the life of the program; setup() starts them in dependency order.
Nrf52840Platform platform;                                                     ///< Clock, alarm, resets.
UarteLink uart(kite::board::UART_RX_PIN, kite::board::UART_TX_PIN, platform);  ///< Link 0: the ESP32.
UsbLink usb;                                                                   ///< Link 1: a PC.
Radio802154 radio(platform);                                                   ///< Radio 0: 802.15.4.
#ifdef KITE_BOARD_XIAO_NRF52840_SX1262
SpimBus sx1262_bus({kite::board::SX1262_SCK_PIN, kite::board::SX1262_MOSI_PIN, kite::board::SX1262_MISO_PIN,
                    kite::board::SX1262_NSS_PIN, kite::board::SX1262_BUSY_PIN, kite::board::SX1262_RESET_PIN,
                    kite::board::SX1262_RXEN_PIN, kite::board::SX1262_DIO1_PIN});  ///< The SX1262's wires.
kite::ports::sx1262::RadioSx1262 sx1262(sx1262_bus, platform,
                                        {kite::board::SX1262_TCXO_VOLTAGE_CODE});  ///< Radio 1: gfsk_raw.
#endif
StatusLed led(kite::board::LED_PIN, kite::board::LED_ACTIVE_LOW);  ///< Host-link indicator.

#ifdef KITE_BOARD_XIAO_NRF52840_SX1262
/// The `board` info TLV of `ready`.
constexpr const char *BOARD_NAME = kite::board::SX1262_BOARD_NAME;
#else
/// The `board` info TLV of `ready`.
constexpr const char *BOARD_NAME = kite::board::NAME;
#endif
/// The `chip` of `ready`: the MCU that runs the firmware; each radio's chip is in its descriptor.
constexpr ::bridle::ChipId CHIP_ID = kite::models::nrf52840::CHIP_ID;

/// What `ready` reports about this build.
const kite::core::DeviceInfo DEVICE_INFO = {
    KITE_FW_VERSION, BOARD_NAME, CHIP_ID, kite::models::nrf52840::DEVICE_CAPS,
#ifdef KITE_DEV
    true  // the development-only radio params
#else
    false
#endif
};

kite::core::KiteCore core(DEVICE_INFO, platform);  ///< The portable core.

}  // namespace

/// Arduino entry point, once after reset: starts the platform, the links and the core. The first
/// message on either link is the unsolicited `ready` (spec §2.1).
void setup() {
  platform.begin();
  radio.begin();
  led.begin();
  Serial.begin(115200);  // USB CDC ignores the baud rate
  uart.begin();
  core.add_radio(radio);
#ifdef KITE_BOARD_XIAO_NRF52840_SX1262
  core.add_radio(sx1262);  // attached first, so a start-up fault reaches the host as error(radio_fault)
  sx1262_bus.begin();
  sx1262.init();
#endif
  core.add_link(uart);
  core.add_link(usb);
  core.start();
}

/// Arduino entry point, repeatedly: one pass of the core and the radio, and the LED, which blinks
/// until a host has sent a valid command and is then solid.
void loop() {
  core.poll();
  radio.poll();
#ifdef KITE_BOARD_XIAO_NRF52840_SX1262
  sx1262.poll();
#endif
  const bool host_known = core.links().host_link() != kite::core::HostLinks::NO_LINK;
  led.set(host_known || (platform.now_us() / BLINK_HALF_PERIOD_US) % 2 == 0);
#ifdef KITE_DEV
  // The measurement of ADR 0005: a `log` event (when the host enabled them) names the longest
  // critical section seen, whenever a period has passed and the value grew.
  static uint32_t last_report_us = 0;
  static uint32_t reported_max_us = 0;
  static uint32_t reported_hfxo = 0;
  static uint32_t reported_lost = 0;
  static uint32_t reported_latency_us = 0;
  static uint32_t reported_timer3_us = 0;
  static uint32_t reported_callback_us = 0;
  static uint32_t reported_radio_us = 0;
  if (platform.now_us() - last_report_us >= CRITICAL_REPORT_PERIOD_US &&
      (platform.longest_critical_us() != reported_max_us || radio.hfxo_restarts() != reported_hfxo ||
       radio.rx_lost() != reported_lost || radio.rx_latency_max_us() != reported_latency_us ||
       Nrf52840Platform::longest_timer3().max_us() != reported_timer3_us ||
       core.timers().longest_callback().max_us() != reported_callback_us ||
       radio.longest_handler().max_us() != reported_radio_us)) {
    last_report_us = platform.now_us();
    reported_max_us = platform.longest_critical_us();
    reported_hfxo = radio.hfxo_restarts();
    reported_lost = radio.rx_lost();
    reported_latency_us = radio.rx_latency_max_us();
    kite::core::LongestSpan timer3;
    kite::core::LongestSpan callback;
    kite::core::LongestSpan radio_handler;
    {
      // The handlers update a span's length and its `what()` together; copied with them masked, the two match.
      const kite::core::CriticalSection copy(platform);
      timer3 = Nrf52840Platform::longest_timer3();
      callback = core.timers().longest_callback();
      radio_handler = radio.longest_handler();
    }
    reported_timer3_us = timer3.max_us();
    reported_callback_us = callback.max_us();
    reported_radio_us = radio_handler.max_us();
    // Formatted before the section: vsnprintf takes about 100 µs, which the section would otherwise
    // measure as itself and report as the longest one.
    char text[kite::core::LOG_TEXT_MAX + 1];
    snprintf(text, sizeof(text),
             "critical max %" PRIu32 " us in 0x%" PRIx32 " out 0x%" PRIx32 ", hfxo %" PRIu32 ", irq %" PRIu32
             " us, lost %" PRIu32,
             reported_max_us, platform.longest_critical_entry(), platform.longest_critical_exit(), reported_hfxo,
             reported_latency_us, reported_lost);
    // The handler spans are a second line: the first fills the 80 characters a `log` event carries.
    char handlers[kite::core::LOG_TEXT_MAX + 1];
    snprintf(handlers, sizeof(handlers),
             "timer3 %" PRIu32 " us, cb %" PRIu32 " us 0x%" PRIxPTR ", radio %" PRIu32 " us ev 0x%" PRIxPTR,
             timer3.max_us(), callback.max_us(), callback.what(), radio_handler.max_us(), radio_handler.what());
    kite::core::CriticalSection section(platform);
    core.logger().log(::bridle::LogLevel::WARN, "%s", text);
    core.logger().log(::bridle::LogLevel::WARN, "%s", handlers);
  }
#endif
}
