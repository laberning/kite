# ADR 0001: PlatformIO with the Adafruit nRF52 Arduino core

**Status:** Accepted · **Recorded:** 2026-09

## Context

Kite runs on nRF52840 boards with a UF2 bootloader (Adafruit ItsyBitsy nRF52840 Express, Seeed XIAO
nRF52840). Its timing-critical work (strobe slots, turnaround, idle scanning) needs the RADIO,
TIMER and PPI peripherals programmed directly. Its maintainers and testers build ESPHome, which
uses PlatformIO, and the host tests follow Home IO Control's Makefile and GoogleTest setup.

## Options considered

- **Zephyr / nRF Connect SDK**, with native_sim, ztest and MCUboot. Strongest for firmware updates
  over the air, but heavier, and unlike every tool the maintainers already use.
- **Bare nrfx with a Makefile.** No framework to work around, but USB CDC-ACM, startup code and the
  bootloader integration would all be written from scratch.
- **PlatformIO with the Adafruit nRF52 Arduino core** (chosen). The core matches the boards' UF2
  bootloader and provides USB CDC-ACM; nothing timing-critical goes through it.

## Decision

- PlatformIO builds the firmware (`platformio.ini`, one environment per board), with the platform
  version pinned there and PlatformIO Core pinned by `scripts/pio.sh`.
- The Adafruit core provides startup, USB CDC-ACM, the bootloader integration and `millis()`.
  RADIO, TIMER, PPI, UARTE and SPIM are programmed through nrfx directly.
- Bluefruit is never started: the SoftDevice would take the RADIO, TIMER0 and PPI.
- The Seeed XIAO nRF52840 has no board in the official platform; `boards/seeed_xiao_nrf52840.json`
  describes it for the Adafruit core, with a linker script for its SoftDevice S140 7.x layout.
- The portable core is plain C++17 and builds on the host with the same Makefile rules as Home IO
  Control's tests.

## Consequences

- One build system for the ESP32 side and the co-processor side.
- The Adafruit core's own sources are compiled with its warnings; `-Werror` applies to Kite's
  sources only.
- If the in-application firmware update ever needs MCUboot, this decision is revisited.
