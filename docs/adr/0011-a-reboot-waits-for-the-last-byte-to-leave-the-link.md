# ADR 0011: A reboot waits for the last byte to leave the link

**Status:** Accepted, amends [ADR 0005](0005-commands-run-in-short-critical-sections.md) (the reboot drain) · **Recorded:** 2026-11

## Context

ADR 0005 has `soft_reset` and `enter_bootloader` queue their `ack` and reboot once the output has left, "or after
`REBOOT_DRAIN_MAX_MS`". Three details of that were wrong or open:

- **The bound.** A USB port withholds every byte until the host has had it open for `OPEN_SETTLE_MS` (300 ms). A bound
  of `REBOOT_DRAIN_MAX_MS` (200 ms) counted from the command therefore expires while the link still holds the replies
  for a working host, and the reboot cuts off every reply queued before it. Observed on hardware over USB CDC-ACM: a
  host that sent a `hello` and a `soft_reset` at once after opening the port received neither the `ready` nor the
  `ack`, in 5 of 5 trials.
- **What "left" means on USB.** An empty transmit FIFO does not mean the host has the bytes: they sit in the
  endpoint buffer until the host polls the bulk IN endpoint. A reset in that window drops them. Observed on hardware
  on a port that had been open for a second: the `ack` of a `soft_reset` was lost in 4 of 7 trials.
- **What "left" means on the UART.** The DMA's `ENDTX` event is documented as "last TX byte transmitted". Whether the
  last byte's stop bit has left the pin at that moment is not stated.

## Options considered

- **`TASKS_STOPTX` and `EVENTS_TXSTOPPED` on the UART.** An explicit event instead of a timed wait, but stopping the
  transmitter at every drain check interferes with the transfer and nothing available documents that the stop bit
  has left by then.
- **A fixed drain time for every link.** Simple, but it either cuts off a USB reply that is still withheld or makes
  a reboot over a UART wait for nothing.
- **Each link's longest withholding time plus the drain time, and an idle test per link** (chosen).

## Decision

- **The bound is the link's longest withholding time plus `REBOOT_DRAIN_MAX_MS`.** A link reports the first through
  `LinkHal::tx_withhold_max_ms()` (USB: `OPEN_SETTLE_MS`; the default is 0), the host links take the largest, and
  the dispatcher bounds the reboot at that plus `REBOOT_DRAIN_MAX_MS` (`reboot_drain_bound_ms()`), counted from the
  command. A link that never takes the bytes (a host that does not read, a closed port) still cannot hold the
  reboot back.
- **On USB, "left" means the host has collected the last IN packet.** `tx_idle()` is true when the transmit FIFO is
  empty and the bulk IN endpoint is not busy.
- **On the UART, "left" means the last stop bit has left.** `tx_idle()` is true one character time (10 bits for 8N1,
  from the build's baud rate, ADR 0008) after `ENDTX` is first seen, on the platform clock. The nRF52840's explicit
  `TXSTOPPED` event is not used: the documentation available to the project calls it only "transmitter stopped" and
  does not say that the stop bit has left by then. The wait applies only to the idle decision; the next transfer
  starts at `ENDTX`.

## Consequences

- A reply to a reset reaches a host that opened its USB port within `OPEN_SETTLE_MS` before the command. A board
  with a USB port may take up to `OPEN_SETTLE_MS` plus `REBOOT_DRAIN_MAX_MS` to reboot, also for a host on the UART.
- On the same hardware, the `hello` and the `soft_reset` sent at once after opening are both answered in 5 of 5
  trials, and the board sends the `ack` of a `soft_reset` on a port open for a second before it reboots. That `ack`
  can still be lost on the host (10 of 50 trials): the host's operating system discards input the program has not
  read when the port hangs up. The board cannot prevent that; a host takes the boot `ready` after the reset as its
  confirmation ([USB behaviour the tools know about](../development.md#usb-behaviour-the-tools-know-about)).
- The UART wait is at most one character time (87 µs at 115200, 10 µs at 1 Mbaud) and costs nothing at run time
  outside a reboot.
- The UART rule rests on the documented meaning of `ENDTX`, not on a measurement of the wire; it is not measured on
  hardware.
- A measurement that shows `TXSTOPPED` follows the stop bit would let the wait be replaced by the event.
