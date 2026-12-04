/// @file main.cpp
/// @brief The loader of an nRF52840 board: the boot decision, then the application or the update protocol on the UART.
/// @ingroup kite_loader
///
/// Order of a boot: the request of `enter_loader` is read and cleared first, then the state page and the application's
/// first words decide (decide_boot()). The application starts, or the loader serves the UART until the host starts the
/// application (`loader_exit`, or `fw_end` after the stored image's hash matched). Nothing here is allowed to leave the
/// board unable to take an update: whatever cannot be done ends in a reset or in loader mode, never in a wait that
/// has no end.

#include "app_image.h"
#include "handover.h"
#include "layout.h"
#include "loader.h"
#include "loader_clock.h"
#include "loader_core.h"
#include "models/nrf52840_reset.h"
#include "nvmc_flash.h"
#include "polled_uart.h"
#include "retained_request.h"
#include "selected_board.h"
#include "start_rule.h"

#include <nrf.h>

#ifndef KITE_FW_VERSION
#error "KITE_FW_VERSION is set by scripts/pio_version.py: build through platformio.ini"
#endif

#if defined(KITE_S140_V6)
#define KITE_ACTIVE_LAYOUT kS140V6
#elif defined(KITE_S140_V7)
#define KITE_ACTIVE_LAYOUT kS140V7
#else
#error \
    "no SoftDevice variant: build through platformio.ini (scripts/pio_layout.py defines KITE_S140_V6 or KITE_S140_V7)"
#endif

namespace kite::loader {

namespace {

/// The areas of this board.
constexpr Layout kLayout = KITE_ACTIVE_LAYOUT;

/// The longest the loader takes to answer any command, in ms (`max_reply_ms`, spec §3.3): the hash of the longest
/// application the layout allows (`kLayout.app_bytes()`, 774 KB at most) at a rate far below the chip's, plus an erase
/// of the state page and the write of the record. Kite is a seventh of that, so the usual reply is much quicker.
/// \todo Measure the `fw_end` reply on a board and state the number it shows.
constexpr uint16_t kMaxReplyMs = 2000;

/// The `ready` of the loader on this board.
constexpr LoaderIdentity kIdentity{KITE_FW_VERSION, board::BOARD_NAME, kMaxReplyMs};

/// True when the first words of the application make it startable on this board.
bool application_startable() { return is_startable(read_application_header(kLayout), kLayout); }

}  // namespace

[[noreturn]] void loader_main() {
  quiesce_interrupts();
  const bool requested = take_loader_request(NRF_POWER->GPREGRET2);
  // After `enter_loader` the reset that brought the loader here was the application's soft reset, whatever RESETREAS
  // says about it. RESETREAS itself is left alone: the application's start-up reads and clears it.
  const bridle::ResetCause cause =
      requested ? bridle::ResetCause::SOFT : models::nrf52840::reset_cause_from_resetreas(NRF_POWER->RESETREAS);

  NvmcFlash flash(kLayout.flash_layout());
  LoaderCore core(kIdentity, kLayout.flash_layout(), flash, cause);
  if (decide_boot(requested, core.application_valid(), application_startable()) == StartDecision::APPLICATION)
    start_application(kLayout);  // returns only when the SoftDevice refused the hand-over: loader mode below

  clock_begin();
  PolledUart uart(board::UART_RX_PIN, board::UART_TX_PIN);
  uart.begin();
  Loader loader(core, uart);
  loader.start();
  for (;;) {
    loader.poll();
    if (loader.start_application_due()) {
      // The reply is out. An application that cannot start is not started: the reset brings the loader up again,
      // which says so in its `ready` and takes the next update.
      if (!application_startable())
        NVIC_SystemReset();
      uart.stop();
      clock_end();
      start_application(kLayout);
      // The SoftDevice refused the hand-over. The reset brings the loader up again, which tries once more at boot and
      // stays in loader mode if it is refused there too.
      NVIC_SystemReset();
    }
  }
}

}  // namespace kite::loader
