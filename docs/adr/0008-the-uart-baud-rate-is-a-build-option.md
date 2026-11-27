# ADR 0008: The UART baud rate is a build option

**Status:** Accepted, amended by [ADR 0015](0015-the-uart-receiver-is-never-stopped.md) (no flush after an idle time exists) · **Recorded:** 2026-10

## Context

The specification ([§2.1](https://github.com/laberning/bridle/blob/bridle-v0.6.0/README.md#21-transport-bindings)) fixes the UART at 1 000 000 baud, 8N1, and lets a port offer 115 200, 230 400,
460 800 or 921 600 as a build option, both sides set alike. Not every UART reaches 1 Mbaud: a USB-UART adapter on a
bench, a host whose UART cannot, or a wiring that does not carry it. A CP2102 module received Kite's frames at
1 Mbaud but sent frames Kite's receiver rejected with framing errors, while it answered every command from 115200
to 921600; the part's own table of baud rates has no 1 000 000.

## Options considered

- **Always 1 Mbaud.** What the specification says, and nothing to get wrong, but a host that cannot reach it cannot
  talk to the board at all.
- **A Bridle param that sets the rate at run time.** The host side of the link is fixed by its configuration, so a
  host that changes the rate cuts itself off from the board, and the link then stays silent with no way back except
  a reset, which the host can no longer send. A param the specification does not define is also a protocol change.
- **A build-time option for any build** (chosen).

## Decision

`KITE_UART_BAUD` selects the rate of any build, release or development: 115200, 230400, 460800, 921600 or 1000000
(the rates the UARTE offers from 115200 up; any other value is a compile error). The default stays 1 Mbaud. Home IO
Control's `uart: baud_rate:` for `radio_type: bridle` accepts the same list and warns when it differs from 1 Mbaud.
The idle time after which a partial receive buffer is flushed scales with the rate (30 byte times), so a slow
adapter's pause inside a frame does not split it.

## Consequences

- A user who builds Kite for another rate sets it on both sides; a mismatch looks like a board that never answers,
  which Home IO Control's start-up error and warning name.
- The build flag is the only difference between the rates; the Makefile's own test covers it.
- A run at a lower rate says nothing about 1 Mbaud timing, which still needs a peer that sends it. The bench record
  says which rate each run used.
- A host that receives with the 802.15.4 radio needs 460800 baud or more (spec §2.1): another controller's wake
  train puts a frame on the air every millisecond, and at 230400 baud its `rx_start` and `rx_frame` events take
  longer than that, so the event queue overflows. 115200 and 230400 stay for a host that uses only the
  `gfsk_raw` radio.
