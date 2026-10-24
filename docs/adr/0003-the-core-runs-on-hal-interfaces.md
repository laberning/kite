# ADR 0003: The core runs on HAL interfaces; a simulator and the ports implement them; chip facts live in models

**Status:** Accepted · **Recorded:** 2026-09

## Context

Kite's behaviour (command validation, the radio state machines, the strobe, the idle scan, the event
queue) must be tested without hardware, and the same checks that qualify a board must qualify the
code. The chip-dependent parts (RADIO registers, PPI, timers, the UART and USB drivers) cannot
run on the host. What the chip *advertises* (its band, power steps, ramp-up time, jitter) is needed
by the port and by anything that pretends to be the port.

## Options considered

- **A simulator that replaces the core**, reimplementing the behaviour for the host. Two
  implementations of every rule, and the tests would prove the copy.
- **A simulator that replaces the ports** (chosen): the core is written against interfaces
  (`src/hal/`), the ports implement them for the chip, and `sim/` implements them for the host, so
  the code under test is the code that ships.
- **Two copies of the chip's numbers**, one in the port and one in the simulator. They drift, and
  the simulator would advertise a radio the hardware is not.
- **Chip facts as data in `src/models/`** (chosen), included by the port and the simulator and never
  by the core.

## Decision

- `src/core/` is portable C++17 and talks to hardware only through `RadioHal`, `PlatformHal` and
  `LinkHal`. It reads chip facts (ramp-up time, strobe jitter, band) from `RadioHal::info()`.
- `src/models/<chip>_<profile>.h` holds a chip's radio as constants and pure functions with a
  datasheet source for each value, and host unit tests. The port programs registers with them; the
  simulator reports the same numbers.
- The core owns all timing. A port's transmit primitive sends one frame at one time; a strobe is the
  core issuing a sequence of them. That keeps the strobe schedule, the retune guard and the scan
  under host test.
- `make include-graph` enforces the direction: the core never includes a model or a port.

## Consequences

- A rule is implemented once and exercised on the host by unit tests, by the simulator against
  the conformance checks, and on hardware by the same checks.
- The port is thin: register access, interrupt wiring, and the errata workarounds. What it cannot
  test on the host, the bench checks cover.
- Adding a chip means a new model, a new port and a HAL implementation; the core does not change.
