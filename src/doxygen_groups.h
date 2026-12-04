#pragma once

/// @file doxygen_groups.h
/// @brief The Doxygen groups every source file of Kite names in its `@ingroup`.

/// @defgroup kite_codec Bridle codec
/// @brief Portable C++17: COBS, CRC-16/KERMIT, message framing and every Bridle message body, with
/// the codes taken from the header generated from the spec's `.ksy`.

/// @defgroup kite_core Portable core
/// @brief Portable C++17 that turns Bridle commands into radio operations: time, the 802.15.4 and
/// `gfsk_raw` profile facts, the event queue, the host links, the dispatcher and the radio state machines.
/// It builds on the host and reaches hardware only through the interfaces of `kite_hal`.

/// @defgroup kite_hal Hardware abstraction
/// @brief Interfaces only: a radio, the platform's clock and reset services, a host link, the wires of
/// an SX126x radio, and the events a radio reports to the core. Ports and the simulator implement them.

/// @defgroup kite_models Chip models
/// @brief A chip's radio as plain data and pure functions (what it advertises, its power steps,
/// its register values). Shared by the port and the simulator so both describe one radio.

/// @defgroup kite_sim Simulator
/// @brief The host implementation of the HAL: simulated time, a platform, host links, an 802.15.4
/// radio of the nRF52840 model, a `gfsk_raw` radio of the SX1262 model and the air between radios and peers.
/// The core runs on it unchanged.

/// @defgroup kite_tests Test support
/// @brief Fakes and helpers for the host tests.

/// @defgroup kite_ports Ports and boards
/// @brief Chip- and board-specific code (the nRF52840 platform, links and radio, the SX1262 radio over a
/// SPI bus, and the pins of each board), and `main.cpp`, the one place that names concrete ports.

/// @defgroup kite_loader Loader
/// @brief The permanent loader that sits in front of the application and starts it (`loader/`). Its own image with
/// its own linker script: the portable logic that serves the update messages over the codec's framing and stores,
/// checks and validates an application, the flash layout it shares with the application, and its nRF52840 port (UART,
/// NVMC, start-up and the hand-over to the application linked behind it).
