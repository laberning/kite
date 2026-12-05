# ADR 0018: The loader serves the update messages and never hangs

**Status:** Accepted, amends [ADR 0006](0006-no-hardware-watchdog.md) (the loader is a second program on the board; it runs no watchdog either, and it is the one that writes flash); amended by [ADR 0019](0019-the-release-carries-the-loader-and-an-update-assumes-no-crc-check.md) (the loader's `fw_version` is its own) and by [ADR 0020](0020-kite-states-per-link-whether-the-loader-serves-it.md) (the application states per link whether the loader serves it) · **Recorded:** 2026-12

## Context

The loader of [ADR 0017](0017-the-loader-and-the-application-share-a-fixed-flash-layout.md) takes a new application
over the UART, stores it, checks it and starts it (spec §3.3). It cannot be updated over the link, so it must be small,
tested without hardware where it can be, and unable to leave a board that needs USB: a board that hangs in the loader, or
starts an application that is not a program, can only be repaired by a UF2 over USB.

[ADR 0006](0006-no-hardware-watchdog.md) records that the application starts no watchdog, because a watchdog outlives
the reset into the bootloader. The application writes no flash; the loader does, and it is the only code that does.

## Decision

**What it serves.** `hello` (its `ready`, with the loader marker), `fw_begin`, `fw_data`, `fw_end` and `loader_exit`;
every other command is `error(unknown_type)`. It serves the UART only, at the pins and baud rate of the application's link
(the same board files and the same `KITE_UART_BAUD`, ADR 0008). It has no USB, no radio and no Arduino core: its own
start-up code and linker script, no C runtime, no heap, no globals (the linker refuses a `.data` or `.bss`), and no
interrupt enabled. Its vector table holds the core exceptions only and every fault resets the chip.
The loader is the one program of the board that no update can reach, so what it shares with the application is the
codec's framing and the board's pins, nothing else.

**The start rule, in this order.** After a reset the loader reads and clears the application's request
(`GPREGRET2`, ADR 0017); the `reset_cause` of its `ready` is `soft` when the request was there, otherwise the one the chip's
reset reason gives (the loader leaves that register alone, because the application reads it). Then it decides
(`decide_boot()`): the application starts only when the state page holds a complete record, the SHA-256 of the stored
application, over the record's length, is the record's (taken at every boot), the application's first
words are a startable vector table (a stack pointer in RAM on a word, a Thumb reset handler inside the application's
area), and no request was made. In every other case the loader serves the UART.

**The hash is checked at every boot.** The loader can never be changed, so it holds the strongest start rule there is:
an application whose bytes are not the ones the record vouches for (flash corruption, an application written
without a record) is never started; the board stays in loader mode and its `ready` says `app_valid` 0. The same check
decides `app_valid` and `app_fw_version` in every `ready`, and `loader_exit`, which answers `no_app` for such an
application. A record that names no bytes or more than the area is no record. The cost is one pass of SHA-256 over the
image at each boot: estimated at about 0.15 s for Kite's 100 KB and about 1 s for the longest image the layout allows
(roughly 100 cycles a byte at 64 MHz; an estimate, not a measurement).

**Order of an update.** `fw_begin` erases the state page first, so the board holds no valid application from then
on; application pages are erased one at a time just before the first chunk that reaches them; words are written in
ascending order, each once between two erases; `fw_end` hashes what flash holds, writes the record last (its commit
word the very last word) and answers. A power loss anywhere leaves a board whose state page has no complete record, which
starts as a loader. The flash driver confines itself to the state page and the application area, checks every erase and
write by reading the flash back, and refuses an address outside them.

**Never hang.** Everything the loader waits for either ends by itself or ends in a reset.
- An application that passes its hash but whose vector table is no program is never started: at boot the loader stays
  in loader mode, and after a `fw_end` or `loader_exit` whose `ack` has left it resets, which brings it up in loader
  mode with its `ready`. The host sees `app_valid` 1 and starts again at `fw_begin`.
- A SoftDevice that refuses the vector table of the application leaves the loader in loader mode (at boot directly,
  after `loader_exit` or `fw_end` through a reset), not in a wait and not in a loop of resets.
- The wait for the UART receiver and transmitter to stop before the hand-over is bounded.
- No hardware watchdog (ADR 0006's reasons hold for the loader too: it would run on into the bootloader).

**The UART is polled and receives continuously.** The loader has no interrupt, but its receiver is the application's
(ADR 0015): the UARTE is never stopped and fills two EasyDMA buffers that follow each other in hardware, so no byte
depends on how deep the chip's receive FIFO is or on how soon a next transfer is started. A hardware byte counter
(`RXDRDY` through PPI into TIMER1) lets a poll hand a frame over without waiting for its buffer to fill. The poll
(`PolledReceiver::read()`) does the work the application's interrupt handler does: it notes the end of a buffer, names
the free buffer for the transfer after it and counts what was lost. It reads `RXSTARTED` before `ENDRX`: the chip
raises the two together at a buffer switch, a poll can fall between them, and only this order never names the free
buffer from a switch whose end it has not yet seen. Its deadline is one buffer's time (64 characters,
640 µs at 1 Mbaud) while the host sends. The loop polls every few µs; what takes long (a page erase of up to 85 ms, the
writes, the hash) happens between a command and its reply, when the host, which sends the next command only after the
reply to the last (spec §3.3), is quiet. A byte lost anyway is counted, fails the frame's CRC and the host asks again
(spec §7). The reception logic lives behind a register seam and is tested on the host with a model of the UARTE
(back-to-back frames at 1 Mbaud, polls held up for less and for more than a buffer's time); the register code is not.

**`max_reply_ms` is 2000.** The longest reply is `fw_end`, `hello` or `loader_exit` over the longest image the layout allows (774 KB at
most); Kite's image takes a seventh of that.

## Consequences

- The loader's decisions (start rule, startable check, the retained request, the layout, the flash window) are portable
  or header-only and tested on the host with the loader's logic; the register code (NVMC, UARTE1, the hand-over) is
  small, read by hand, and run on the bench. The simulator runs the same logic over a flash that fails and loses
  power at every erase and write.
- Every boot, and every `hello` (its `ready` carries `app_valid`), hashes the stored application: the start of Kite is
  delayed by about 0.15 s and a `hello` to the loader by the same. The reply limit (`max_reply_ms`) covers the longest
  image.
- An application written to flash without its record (an application-only UF2 or serial upload) is not started. Every
  install writes the loader's record with the application (ADR 0017).
- A host sees `app_valid` 1 from a loader that will not start the application (the vector table case above). Refusing
  such an image at `fw_end` would need the loader's logic to know the chip's vector table; it does not today.
- The loader loses bytes if the host sends while the loader is busy for longer than a buffer's time with the previous command; they are counted and the frame is asked for again.
- The time the loader takes to answer `fw_end` is an estimate until it is measured on a board.
