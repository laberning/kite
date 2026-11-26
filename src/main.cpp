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
#include "core/longest_span.h"
#include "core/report_schedule.h"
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
/// How often a development build reports its longest critical section, in µs (ADR 0005's 100 µs budget), and how long
/// after the host enables `log` its first report comes.
constexpr uint32_t CRITICAL_REPORT_PERIOD_US = 5000000;

/// What the report last said of a span: its longest and whether it had run at all, so that a span that grew, or ran
/// for the first time (also in under a tick, a longest of 0 µs), is reported once.
struct SpanReport {
  uint32_t max_us{0};  ///< The longest span reported, in µs.
  bool ran{false};     ///< The span had run when it was reported.

  /// What @p span says now.
  static SpanReport of(const kite::core::LongestSpan &span) { return {span.max_us(), span.runs() != 0}; }
  /// True when @p span says something other than this report did.
  [[nodiscard]] bool differs(const kite::core::LongestSpan &span) const {
    return span.max_us() != max_us || (span.runs() != 0) != ran;
  }
};

/// The UART receiver's error flags counted, summed: one number for the report to compare against what it said before.
uint32_t uart_error_flags(const UarteLink::RxErrors &errors) { return errors.overrun + errors.framing + errors.brk; }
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
  // critical section seen, with the handler spans and the transmit probes in the lines after it.
  static kite::core::ReportSchedule schedule(CRITICAL_REPORT_PERIOD_US);
  static uint32_t reported_max_us = 0;
  static uint32_t reported_hfxo = 0;
  static uint32_t reported_lost = 0;
  static uint32_t reported_latency_us = 0;
  static SpanReport reported_timer3;
  static SpanReport reported_callback;
  static SpanReport reported_radio;
  static SpanReport reported_turnaround;
  static uint32_t reported_shortfall = 0;
  static uint32_t reported_uart_lost = 0;
  static uint32_t reported_uart_errors = 0;
  // Only while the host takes `log` events, first a period after it enabled them whatever the values are, then on a
  // change (ReportSchedule): a bench reads the probes after a run by enabling `log` without a reset.
  const auto changed = [&] {
    return platform.longest_critical_us() != reported_max_us || radio.hfxo_restarts() != reported_hfxo ||
           radio.rx_lost() != reported_lost || radio.rx_latency_max_us() != reported_latency_us ||
           reported_timer3.differs(Nrf52840Platform::longest_timer3()) ||
           reported_callback.differs(core.timers().longest_callback()) ||
           reported_radio.differs(radio.longest_handler()) || reported_turnaround.differs(radio.turnaround()) ||
           radio.train().largest_shortfall() != reported_shortfall || uart.rx_lost() != reported_uart_lost ||
           uart_error_flags(uart.rx_errors()) != reported_uart_errors;
  };
  if (schedule.due(kite::core::Logger::enabled(::bridle::LogLevel::WARN, core.event_mask()), platform.now_us(),
                   changed)) {
    reported_max_us = platform.longest_critical_us();
    reported_hfxo = radio.hfxo_restarts();
    reported_lost = radio.rx_lost();
    reported_latency_us = radio.rx_latency_max_us();
    kite::core::LongestSpan timer3;
    kite::core::LongestSpan callback;
    kite::core::LongestSpan radio_handler;
    kite::core::LongestSpan turnaround;
    kite::models::nrf52840::TxTrainCount train;
    {
      // The handlers update a span's length and its `what()` together; copied with them masked, the two match.
      // The report's own sections are left out of the longest-critical measurement it reports.
      platform.exclude_next_critical_from_measurement();
      const kite::core::CriticalSection copy(platform);
      timer3 = Nrf52840Platform::longest_timer3();
      callback = core.timers().longest_callback();
      radio_handler = radio.longest_handler();
      turnaround = radio.turnaround();
      train = radio.train();
    }
    reported_timer3 = SpanReport::of(timer3);
    reported_callback = SpanReport::of(callback);
    reported_radio = SpanReport::of(radio_handler);
    reported_turnaround = SpanReport::of(turnaround);
    reported_shortfall = train.largest_shortfall();
    reported_uart_lost = uart.rx_lost();
    const UarteLink::RxErrors uart_errors = uart.rx_errors();
    reported_uart_errors = uart_error_flags(uart_errors);
    // Formatted before the section: vsnprintf takes about 100 µs, which the section would otherwise
    // measure as itself and report as the longest one. A log event carries 80 characters, so each line is short.
    char text[kite::core::LOG_TEXT_MAX + 1];
    snprintf(text, sizeof(text),
             "critical max %" PRIu32 " us in 0x%" PRIx32 " out 0x%" PRIx32 ", hfxo %" PRIu32 ", irq %" PRIu32
             " us, lost %" PRIu32,
             reported_max_us, platform.longest_critical_entry(), platform.longest_critical_exit(), reported_hfxo,
             reported_latency_us, reported_lost);
    // The spans read "longest us/runs": a run count of 0 means the code never ran, not that it was fast.
    char timers[kite::core::LOG_TEXT_MAX + 1];
    snprintf(timers, sizeof(timers), "timer3 %" PRIu32 " us/%" PRIu32 ", cb %" PRIu32 " us/%" PRIu32 " 0x%" PRIxPTR,
             timer3.max_us(), timer3.runs(), callback.max_us(), callback.runs(), callback.what());
    char radio_line[kite::core::LOG_TEXT_MAX + 1];
    snprintf(radio_line, sizeof(radio_line),
             "radio %" PRIu32 " us/%" PRIu32 " ev 0x%" PRIxPTR ", slot gap %" PRIu32 " us/%" PRIu32,
             radio_handler.max_us(), radio_handler.runs(), radio_handler.what(), turnaround.max_us(),
             turnaround.runs());
    char train_line[kite::core::LOG_TEXT_MAX + 1];
    snprintf(train_line, sizeof(train_line), "tx ends %" PRIu32 " of %" PRIu32 ", short now %" PRIu32 " max %" PRIu32,
             train.hw_ends(), train.armed(), train.shortfall_now(), train.largest_shortfall());
    char uart_line[kite::core::LOG_TEXT_MAX + 1];
    snprintf(uart_line, sizeof(uart_line),
             "uart lost %" PRIu32 " (overrun bytes %" PRIu32 "), flags overrun %" PRIu32 " framing %" PRIu32
             " break %" PRIu32,
             reported_uart_lost, uart.rx_overrun_bytes(), uart_errors.overrun, uart_errors.framing, uart_errors.brk);
    platform.exclude_next_critical_from_measurement();
    kite::core::CriticalSection section(platform);
    core.logger().log(::bridle::LogLevel::WARN, "%s", text);
    core.logger().log(::bridle::LogLevel::WARN, "%s", timers);
    core.logger().log(::bridle::LogLevel::WARN, "%s", radio_line);
    core.logger().log(::bridle::LogLevel::WARN, "%s", train_line);
    core.logger().log(::bridle::LogLevel::WARN, "%s", uart_line);
  }
#endif
}
