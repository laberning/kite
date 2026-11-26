# ADR 0015: The UART receiver is never stopped

**Status:** Accepted, amends [ADR 0008](0008-the-uart-baud-rate-is-a-build-option.md) (the flush after an idle time) · **Recorded:** 2026-11

## Context

EasyDMA hands a buffer to the CPU only when it is full. To deliver the tail of a command without waiting for 64 more
bytes, the UART link stopped the receiver (`STOPRX`) after 300 µs of quiet, which writes the partial buffer out and
raises `RXTO`; the `RXTO` interrupt started the receiver again (`STARTRX`).

A bench with a host that put two commands on the wire, the second a chosen time after the first, showed commands that
never arrived. Between `STOPRX` and `STARTRX` the receiver is off, and a byte the host sends then is lost without
`RXDRDY`: the UARTE never counts it. The window is not the "few microseconds" the link's header assumed: the interrupt
that restarts the receiver runs at level 3 and a critical section ([ADR 0005](0005-commands-run-in-short-critical-sections.md))
holds it off, so the receiver stayed off up to 78 µs on the bench. A byte in flight at `STOPRX` is lost too. A lost byte
is not only a lost command. When it is a frame's delimiter, the next frame merges into it: COBS puts a zero where the
first frame ended, a CRC-16/KERMIT with a zero initial value stays zero over `message, crc, 0x00` and ends in the second
frame's CRC, so the merged frame passes the check and reaches the dispatcher as the first command with a longer body.
The firmware has the fault since the UART link was written.

## Decision

- **The receiver is never stopped.** The two EasyDMA buffers run back to back (`ENDRX -> STARTRX`) for the life of the
  link, so a byte that arrives is received at any instant.
- **A hardware counter says how far the buffer is filled.** Every `RXDRDY` counts, through PPI, in `TIMER1` in counter
  mode, and `ENDRX` latches the count through PPI at the end of every buffer. The main loop samples the count; the
  bytes of the filling buffer that the count says arrived at least one character time ago are in RAM (`RXDRDY` can
  precede the write), and are pushed to the ring from where they lie. The interrupt hands over the rest of a buffer at
  its end. The main loop masks the UARTE interrupt around its hand-over, so the two never push at once. The rules are
  `models::nrf52840::UarteRxStream` and `RxdrdySettle`, tested on the host against a model of the UARTE in time.
- **What the receiver cannot keep is counted.** The ring's overflow, bytes the counter saw that never reached a buffer
  (the count at `ENDRX` exceeds the buffer's bytes) and the UARTE's `ERRORSRC` overrun, framing and break flags are
  counted; the link reports them to `HostLinks` (`LinkHal::take_rx_lost()`), which adds one to `stats.link_err` per
  report. After an overrun flag, partial hand-over waits for the end of the buffer, so the count's offset is never
  read as data; the next buffer's base is the count captured at its `ENDRX`, so an offset never outlives the buffer. A development build logs the totals (`uart lost N, flags …`).
- **`TIMER1` is the counter.** The Adafruit core and its libraries use neither `TIMER0` nor `TIMER1` (the SoftDevice,
  never enabled, is their only user); `TIMER2` is the bootloader's, `TIMER3` is the clock and `TIMER4` the development
  build's `END` counter. PPI channels 8 and 9 are the counter's.
- **No new wire field.** `stats.link_err` is the existing counter of a host link's input that failed.

## Consequences

- No time is left in which the host's bytes are lost: a command is whole whatever the gap after the one before it, and
  a command is handed to the parser one to two sampling intervals plus a character time after its last byte (tens of
  µs), not 300 µs after it.
- The idle time of ADR 0008 no longer exists; a slow adapter's pause inside a frame has no effect, since the parser
  deframes a stream.
- `stats.link_err` also counts lost input, once per report (a run of lost bytes is one), so a frame merged by a lost
  delimiter shows even though its CRC passes. A host reset may count too: the host's boot output on the RX line
  raises framing or break errors, or a frame that fails its CRC, in the receiver. Its byte count and the error flags
  are in the development report only; the report's `overrun bytes` is a count of every byte an overrun cost, found
  when the buffer it belonged to ends, where the `overrun` flag only says that one or more happened since it was read.
- After an overrun flag the bytes of the filling buffer wait until the buffer is full: reading by a count that an
  overrun put ahead of the buffer would read a slot the hardware never wrote. On a line that goes quiet after the
  overrun, the commands in that buffer are answered only when the host sends more input or resets the co-processor.
  A host that follows the specification does one of the two. A reply missing past its timeout is a lost link, on
  which the host pulses the reset line and repeats the handshake
  ([spec §7](https://github.com/laberning/bridle/blob/bridle-v0.8.0/README.md#7-liveness-and-recovery)); the reset
  restarts the firmware and its receive path, so the hold ends and the held command is dropped with it. A host
  without a reset line keeps sending `hello` until it is answered (spec §7), each one adds its bytes, and a buffer
  of 64 bytes ends after a few of them. For a host with a reset line an overrun therefore costs a reset and a new
  configuration whenever a command lies in the held buffer. A host test (`tests/unit/uarte_host_recovery_test.cpp`)
  holds a command this way and shows that repeated `hello` frames release it, in order, and that one frame does not.
- A merged frame that does reach the dispatcher is not executed as the second command: every layout but a TLV list
  consumes its body exactly and answers `bad_length`, and `set_params` judges the whole list before changing anything.
  For every pair of the spec's valid host vectors the merged frame is refused; a `set_params` whose merged tail happens
  to parse as valid TLVs would be applied, which depends on the first frame's CRC.
- The count assumes that a byte is in RAM less than one character time after `RXDRDY`. What only the bench shows is
  that assumption under real bus load; a byte counted at `ENDRX` beyond the buffer's would show as lost bytes in the
  development report on a link that lost none.
- The transmit direction has no stop and restart: each transfer starts at the previous `ENDTX`. The USB link is a
  bulk endpoint with TinyUSB's FIFOs and bus-level flow control and loses no bytes by a restart either.
