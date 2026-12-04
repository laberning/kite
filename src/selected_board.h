#pragma once

/// @file selected_board.h
/// @brief The board the build is for: its pin header and the `board` name of `ready`. The one place that maps the
/// `KITE_BOARD_*` build flag to the board files, for the application (`main.cpp`) and the loader, which must name the
/// same board.
/// @ingroup kite_ports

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

namespace kite::board {

/// The `board` info TLV of `ready`: identifies the build to the host, and the board an update image is for.
#ifdef KITE_BOARD_XIAO_NRF52840_SX1262
static constexpr const char *BOARD_NAME = SX1262_BOARD_NAME;
#else
static constexpr const char *BOARD_NAME = NAME;
#endif

}  // namespace kite::board
