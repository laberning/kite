# ADR 0010: A signal reading is taken on request, and its reply waits for it

**Status:** Accepted · **Recorded:** 2026-11 · Supersedes the cached signal reading of [ADR 0009](0009-the-sx1262-runs-from-the-main-loop-behind-a-bus-interface.md)

## Context

[ADR 0009](0009-the-sx1262-runs-from-the-main-loop-behind-a-bus-interface.md) kept the SX1262's RSSI as a reading
refreshed at most 1 ms old, because `get_rssi` was answered inside the command handler, which cannot wait for the SPI.
Until its first reading after a retune or a send the port answered −127 dBm, and on a channel listened on for a long time
it answered a level up to 1 ms old. Bridle 0.8 (§3.1 `get_rssi`) asks for a fresh reading taken after the command
arrives, on the frequency the radio receives on, never from a cache and never with a level that stands for "no reading",
with the reply held until then and bounded per profile (§4). A host that checks a channel with readings a millisecond
apart relies on it.

The nRF52840 port already waited for its receiver, but only while it ramped up. After a retune from receive or after a
send the radio passes through its disable states first, where a sample would return the register's earlier value.

## Options considered

- **Refresh the SX1262's cached reading faster.** Still a value measured before the command, and still none right after
  a retune; Bridle 0.8 rules out any cache.
- **Answer `get_rssi` later and let other replies pass it.** Bridle §2.2 keeps replies in the order of their commands,
  and a host may match them first-in, first-out.
- **Refuse a reading during a scan whose dwell is shorter than the reading.** Bridle §3.1 lets the radio extend the
  dwell instead, and a host would otherwise have to know each radio's settle.

## Decision

- **The reply is queued when the reading arrives.** `RadioHal::request_rssi()` replaces `read_rssi()`; the port answers
  with `CoreEvents::on_rssi()`, inside the call when it can, or later from its main loop. A port that cannot take a
  reading reports a radio fault, which answers the `get_rssi` with `error(radio_fault)`.
- **Replies keep their order.** While a reading is open the dispatcher takes no further command from the link
  (`CommandHandler::ready_for_command()`), so no reply overtakes it (Bridle §2.2).
- **The SX1262 port stores the request like its other intents** and reads `GetRssiInst` from `poll()` once the receiver has
  listened for `RX_ON_LATENCY_US + RSSI_SETTLE_US` after `SetRx`, and not before the post-transmission settle after a send.
  It keeps no reading between requests, and reads also while a frame is arriving. The settle figures stay in the model.
- **The nRF52840 port stores the request too** and takes the sample once the receiver has listened on the commanded
  frequency for `RSSI_LISTEN_US` (the disable and the ramp-up) plus `RSSI_SETTLE_US`, counted from the moment the
  receiver was asked to listen: the retune, or the end of a frame sent with `then_rx`. A reading on a channel listened
  on for longer is due at once and answers from inside the call; a reading that is due later is taken by `poll()`. A
  sample taken as soon as the receiver listens read 8 to 10 dB low on the bench, so the receiver is not trusted at
  once. The wait is a due mark and not a busy-wait, so the 60 µs of listening and the settle do not lengthen a critical
  section ([ADR 0005](0005-commands-run-in-short-critical-sections.md): the sample itself, `RSSIPERIOD`, takes 0.25 µs
  by the product specification). A receiver that does not listen within `RSSI_READY_WAIT_US` of the ask, or a sample that
  does not complete, is a fault. `RSSI_SETTLE_US` is 15 µs, measured on the bench
  (docs/testing.md; `KITE_NRF_RSSI_SETTLE_US` rebuilds with another value for a re-measurement), and the core's deadline takes the port's reading time
  (`RadioInfo::rssi_ready_us`, which includes the settle) so it follows the constant.
- **A scan hop that falls due while a reading is open waits for it** (Bridle §3.1, `rx_scan`): the scan holds the hop,
  so the dwell is extended once for each reading by the time the reading needs, and the scan then goes on with the next
  frequency of the list, whose dwell is a full one; a reading that outlasts several dwells skips no frequency. Without it a
  dwell shorter than the receiver's settle restarts the receiver before every reading and none is ever taken. A hop to the
  frequency the radio is already on (a one-frequency list) is not carried out at all, so it neither restarts the receiver
  nor interrupts a frame there (Bridle §3.1).
- **The core gives up on a reading that stays open.** After the profile's bound plus the time the port needs for a reading
  plus a margin (`reading_deadline.h`) the `get_rssi` is answered `error(radio_fault)` and the radio is idle, so a port
  that never answers cannot hold the link. The bounds in that header are the release's `GET_RSSI_REPLY_US` per profile, and the
  release check (`scripts/release_files.py`) refuses an image while a flag in that header marks them as stand-ins.
- **`get_rssi` is answered `radio_busy` while a command waits** behind a frame or a transmission, and the core keeps the waiting
  command until it takes effect (Bridle §2.2).
- **The reply is measured on the co-processor's own clock** by a build with `KITE_RSSI_PROBE`, which logs the span to the
  reply being queued from the main-loop pass that took the command and from the pass before it; the second bounds
  Bridle's span (from the command's last byte) from above. A release build contains no such code path that runs.

## Consequences

- A reading right after a retune or a send costs the receiver's start-up and settle on both radios (a few hundred µs on the
  SX1262, the ramp-up and the settle on the nRF52840); the bound the specification states is the measured maximum plus a margin.
- The core takes no command while a reading is open, so a port must answer or fault. Both ports do, the SX1262 port also
  on a reception that outlasts half the clock's wrap and after a fault (it answers the reading with the fault); the
  simulator's radios too. The core's deadline is the backstop: a port that does neither holds the link only until it,
  and then loses its radio to `radio_fault` (Bridle's error-code table: the radio is idle afterwards).
- A frame the chip has detected but the port has not yet reported is not yet a frame to the core, so a retune or an
  `rx_scan` that arrives in that moment can cut it off. The window is the rest of one main-loop pass on the SX1262 and one
  critical section on the nRF52840; [the architecture page](../architecture.md#commands-that-wait-and-signal-readings)
  states it. The simulator reports events at the instant they happen and cannot reach it.
