# ADR 0009: The SX1262 runs from the main loop behind a bus interface

**Status:** Accepted · **Recorded:** 2026-10 · Amended by [ADR 0016](0016-real-devices-answer-through-the-868-mhz-radio.md) (real devices have answered; replaces the last item of its consequences) · The cached signal reading of its consequences is superseded by [ADR 0010](0010-a-signal-reading-is-taken-on-request-and-its-reply-waits-for-it.md)

## Context

The `gfsk_raw` radio is an SX1262 behind the nRF52840 on SPI. The core calls a radio from its
timer callbacks and critical sections ([ADR 0005](0005-commands-run-in-short-critical-sections.md)): a scan hop
every 2.7 ms, a retune after a frame, the next frame of a strobe. Every section has a budget of 100 µs.
One `SetRfFrequency` and its BUSY wait already exceed that, and a transfer waits for the chip. The chip also
reports its events on one interrupt line, DIO1, which says nothing about when the event happened.

Two things follow. The chip's command sequences are logic worth testing on the host, apart from the SPI
registers. And the time of a preamble, a sync word or the end of a transmission has to be exact to the µs,
since the core's timers and the host's reply windows are built on it.

## Decision

- **A bus interface.** `hal::SpiBus` ([`spi_bus.h`](../../src/hal/spi_bus.h)) is the chip's wires: a
  checked SPI frame, reset, the RF switch, the DIO1 timestamp and a blocking delay for the start-up. The SX1262
  port ([`src/ports/sx1262/`](../../src/ports/sx1262/radio_sx1262.h)) is the chip's command set over it, so it builds
  and is tested on the host against a scripted bus. Only the nRF52840's implementation of the bus
  ([`spim_bus.h`](../../src/ports/nrf52840/spim_bus.h)) is register code. Ports do not include each other, which is why the
  interface lives in `src/hal/`.
- **Intent, not calls.** `receive()`, `idle()` and `transmit()` store what the core wants; `poll()` in the main
  loop runs the SPI. A newer `receive()` replaces one that has not run, so a scan hop costs one store; a
  `transmit()` is never replaced. No SPI runs in an interrupt or inside a critical section; the port takes its
  intent inside one and wraps each callback into the core in one.
- **Time from hardware.** A GPIOTE channel watches the rising edge of DIO1 and a PPI channel captures the
  1 MHz timer (TIMER3) at that edge. The port reads the IRQ word later, but the event has its exact time. DIO1
  stays high until the port clears the word, so a second edge cannot come before the first is handled: one
  capture register and the event flag are enough, and no interrupt is used (GPIOTE's vector is the Arduino core's).
  A later bit that sets while DIO1 is already high has no edge: its time is derived from the earlier one and the
  frame's airtime, and the port says so.
- **A separate firmware.** The environment `xiao_nrf52840_sx1262` builds the board with the Wio-SX1262; the
  plain `xiao_nrf52840` stays single-radio, the 2.4 GHz reference radio. `main.cpp` adds the second radio under
  the board's define and nothing else changes.

## Consequences

- The SX1262 starts a transmission when the main loop reaches `poll()` and the chip has ramped up, not when the
  core asks: the start latency of spec §5 includes the main loop's pass, the chip's ramp, and the clear-channel
  check's settle. Measured, it is
  about 0.86 ms without the check and 1.23 ms with it (20 sends each, [Testing](../testing.md)); the spec allows 3 ms
  for a check on `gfsk_raw`. The check's settle is 113 µs: the shortest settle at which a noise-floor reading is
  no longer below the floor's range (75 µs) and a −47 dBm carrier reads right (50 µs), plus 50 %.
- `tx_done` reports a frame's start as the moment the `SetTx` transfer completed plus the model's start latency, and
  its end as the hardware-captured `TxDone` edge, so the reported duration is the chip's own and a host (or
  `bench868.py txtime`) sees a wrong preamble length. The chip has no edge for the first preamble bit.
- A received frame's end is signalled by the `RxDone` edge, which the port reads some hundreds of µs later. The
  core's end-of-frame timer therefore asks the port (`RadioHal::rx_end_pending()`) whether an end edge is waiting
  before it aborts a frame, and the margin it allows past the nominal end belongs to the model (3 ms), not to the
  profile.
- The port's RSSI is a cached reading, refreshed at most 1 ms old while receiving: `get_rssi` cannot wait for
  the SPI.
- A BUSY that does not fall, device errors after the start-up, a transmission with no `TxDone` by its deadline and a
  `TxDone` that DIO1 never signalled (a line that is not connected) are each a radio fault, reported once as
  `error(radio_fault)` with the port's code; the radio then stays quiet until the device restarts. The 802.15.4 radio
  is unaffected. A fault at boot reaches the host with its first command.
- The image grows by about 7.5 kB of flash and 0.6 kB of RAM over the plain XIAO build (94.5 kB against 87.0 kB).
- The GPIOTE channel 7, the PPI channel 5 and TIMER3's capture channel 4 (shared with the 802.15.4 radio's
  PHYEND, which is idle while the SX1262 is active) are claimed in
  [`peripherals.h`](../../src/ports/nrf52840/peripherals.h).
- The port is measured against a reference radio and phantom nodes, not against a real io-homecontrol device: its
  transmissions decode on a Heltec V3 on all three channels, it receives the V3's frames through the idle scan
  (89 of 90 with a 1024-byte preamble), and an ESP32-C3 host ran it for an hour with no resync and no radio fault
  ([Testing](../testing.md#bench-record)).
