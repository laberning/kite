# ADR 0016: Real devices answer through the 868 MHz radio

**Status:** Accepted, amends [ADR 0009](0009-the-sx1262-runs-from-the-main-loop-behind-a-bus-interface.md) (its Consequences: the port is not measured against a real io-homecontrol device) · **Recorded:** 2026-12

## Context

[ADR 0009](0009-the-sx1262-runs-from-the-main-loop-behind-a-bus-interface.md) recorded the SX1262 port as measured against a reference radio and phantom nodes only. On 2026-12-04 a Home IO Control hub on an ESP32-C3 SuperMini (its main branch, Bridle protocol 0.10, `bridle_band: io_868`) used the XIAO nRF52840 with the Wio-SX1262 as its 868 MHz radio and addressed two real devices it is paired with. The firmware was the development build `0.9.0-dev.3+gda0d5c2` for `xiao_nrf52840_sx1262`, one commit before the 0.10.0 tag; that commit changes only the pinned Bridle commit, so `src/` and the protocol headers are those of 0.10.0.

## Decision

The `gfsk_raw` radio of the XIAO with the Wio-SX1262 stays for testing and development only, as the [README](../../README.md) says. The sentence of ADR 0009 that no real device was involved is replaced by what the bench showed. The conformance level of no check changes.

## What the bench showed

- **A Somfy Izymo dimmer** answered 20 of 20 status reads on the first try (45 to 47 ms after the start of the try, the host's channel check and the transmission included), the same 20 reads from a Heltec V3 with an SPI SX1262 were also 20 of 20. Fifteen light commands (on, off and 50 %, five times each), each challenged by the dimmer and answered on the first try, were each followed by a status read that reported the commanded level.
- **A Somfy Sunea io awning** answered a status read at rest, then open, stop and close, each authenticated, with position feedback (8 % after 6 s of opening, stopped at 17 % after the stop, 0 % after the close). Every exchange answered on the first try except the stop during the move, unanswered on try 1 and answered on try 2.
- **Preamble on air.** An SDR receiver decoded 19 of 19 frames of the host (SNR about 35 dB, CRC valid). The 48-byte preamble measured 10.104 ms for 10.000 ms programmed, the 2448-byte wake-up preamble 510.104 ms for 510.000 ms: 4 bits (0.1 ms) more than programmed on every frame, as on the V3. The decoder reads a preamble exactly at 38 dB and within 2 bits from 23 dB down to about 8 dB.
- **The host's send overhead.** The time from the host's `tx` command to its `tx_done`, beyond the host's estimate of the frame's air time and the command's UART transfer: over 207 tries at 868 MHz a median of 2.73 ms, a 95th percentile of 3.17 ms and a maximum of 4.36 ms, so every try stayed within 5 ms of the estimate. At 2.4 GHz over 87 tries a median of 1.64 ms and a maximum of 2.27 ms.
- **The recorded session.** The boot and four exchanges to phantom nodes, recorded from the same host on the same board, replace the session of the same name that was recorded on 2026-10-24 (protocol 0.5, migrated to 0.10). `make session-replay` replays it against the simulator.

The hub's side of the same run, with the frames as golden captures, is [Home IO Control ADR 0148](https://github.com/laberning/home_io_control/blob/main/docs/adr/0148-real-devices-answer-through-the-868-mhz-coprocessor.md).

## Consequences

- The 868 MHz radio is verified against one real dimmer and one real awning at the bench's path loss, on one board and one build. Other 868 MHz devices, other boards and a longer run are not.
- The 868 MHz radio's transmit bytes and timing, receive, clear-channel check and false preambles are still the measurements of protocol 0.4, as the README says; this run does not repeat them.
