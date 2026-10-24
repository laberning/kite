# ADR 0004: Kite answers Bridle on both the UART and USB CDC-ACM

**Status:** Accepted · **Recorded:** 2026-10

## Context

The spec ([§2.1](https://github.com/laberning/bridle/blob/bridle-v0.5.0/README.md#21-transport-bindings)) defines two transport bindings for the same protocol: a UART
(1 000 000 baud, 8N1, no flow control) to the ESP32 host, and USB CDC-ACM to a PC. A co-processor may
implement one or both. Kite has to be useful in two situations at once: wired to an ESP32 in a
deployment, and on a developer's bench, where a PC drives it with the conformance runner and the
session tools and no USB-UART adapter is at hand.

## Options considered

- **UART only.** One link, no selection rule. Every PC tool then needs a USB-UART adapter, and the
  board's own USB port (which the UF2 bootloader needs anyway) carries nothing.
- **USB only** on the bench and UART in deployment, as two firmware builds. Two builds to keep in
  step, and the one that ships is not the one that is tested on the bench.
- **Both links in one build** (chosen). The core serves each as a `LinkHal`; the first link on which a
  valid command arrives is the host link until the next reset, and the other answers
  `error(link_in_use)`.

## Decision

- Kite sets device capability `usb_cdc` and serves a UART link (`uarte_link.h`, EasyDMA reception,
  no `Serial1`) and a USB link (`usb_link.h`, over the core's `Serial`) in one build.
- `HostLinks` ([`src/core/host_link.h`](../../src/core/host_link.h)) owns the selection: an invalid
  frame selects nothing, a valid command selects its link, a command on the other link is answered
  there with `error(link_in_use)`, and no events go to it. A reset releases the binding (check C14
  tests both directions).
- Both links are non-blocking byte streams. A USB host that stops reading, or has not opened the
  port, takes nothing, and the events wait in the queue under the drop rules of spec §6 like any
  host that does not read; the main loop never waits for it.
- The USB port carries Bridle frames only: no debug text is written to it. Spec §2.1 would allow raw
  text while the USB port is not the host link; `log` events are the debug channel instead, so the
  same text reaches whichever link is the host link and a conformance run sees it.

## Consequences

- A PC with a USB cable can run every check and every session tool against a board in a deployment
  wiring, as long as the ESP32 has not spoken first. Once the UART is the host link, the USB port
  answers `link_in_use` until the next reset, which is the point of the rule.
- Two links cost RAM for their buffers and deframers; the UART link's are sized for 100 bytes per
  millisecond (`uarte_link.h`), the USB link keeps none of its own beyond the core's FIFO.
- The bench needs the adapter only for the UART runs (C14, and C1/C9/C11/C17 on that link).
