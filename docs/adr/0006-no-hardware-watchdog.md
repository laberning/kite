# ADR 0006: Kite runs no hardware watchdog

**Status:** Accepted, amended by [ADR 0018](0018-the-loader-serves-the-update-messages-and-never-hangs.md) (the loader, a second program on the board and the one that writes flash, runs no watchdog either) · **Recorded:** 2026-10

## Context

A co-processor that hangs would normally be caught by the chip's watchdog. The nRF52840's watchdog
cannot be stopped once started, and a soft reset (`NVIC_SystemReset()`, which the 1200 bps touch of
a serial upload, the Adafruit core's `enterUf2Dfu()` and Bridle's `enter_bootloader` all use) does
not reset it (Nordic staff state that the product specification's reset-behavior table lists it as not
reset by a soft reset or a CPU lockup reset). The bootloader the boards carry (Adafruit's) does not feed it. So an application that starts
the watchdog hands it to the bootloader, which is reset after one timeout and drops back into the
application: serial DFU then succeeds or fails by a race, and `enter_bootloader` cannot hold. Both
were seen on the bench with a 2 s watchdog. Nordic's own answer in the forums is that "the WDT keeps
running in DFU mode, so it needs to be reloaded in the bootloader".

## Options considered

- **A hardware watchdog in the application** (the first design). Breaks the update paths above.
- **Feeding it from the bootloader.** Needs a modified bootloader on every board, which Kite does
  not control (the boards ship with Adafruit's and Seeed's).
- **Resetting into the bootloader through the watchdog itself** (stop feeding, let it expire).
  Unverified (it depends on a watchdog reset clearing the watchdog) and impossible for the 1200 bps
  touch, whose reset the Adafruit USB library performs.
- **No hardware watchdog** (chosen). A hang is the host's to detect: the host knows when a command
  goes unanswered, and the reset line and `soft_reset` are the recovery the spec already defines
  (§2.1).

## Decision

Kite starts no watchdog. A CPU lockup still resets the chip (`RESETREAS.LOCKUP`, reported as reset
cause `watchdog` by the model), and every other recovery goes through the host.

## Consequences

- Serial upload (`make upload`) and `enter_bootloader` work on every build.
- A hang with the CPU still running (an endless loop in a handler) is not recovered by the board
  alone. A software watchdog (an interrupt that resets when the main loop stops running) would cover
  it without touching the bootloader; it is not written, because nothing has hung yet.
