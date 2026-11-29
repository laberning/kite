# ADR 0005: Commands run in short critical sections; radio events are queued from ISRs in the order they happen

**Status:** Accepted, amended for Bridle 0.5 (`set_params`), amended by [ADR 0011](0011-a-reboot-waits-for-the-last-byte-to-leave-the-link.md) (the reboot drain) · **Recorded:** 2026-09

## Context

Two contexts touch the core's state. The main loop takes a command from a host link, validates it
and drives a radio. The radio's interrupt (a frame arrived, a transmission ended, the clear-channel
check failed) and the timer interrupt (a strobe slot, the RX end timeout) report events and drive
the same radio. Left alone they race: a `tune` could land between the SFD interrupt and the code that
records that a frame is arriving, and two writers could interleave in the event queue.

The host also reads the order of events as a fact (spec §6): `rx_frame`, `rx_abort` and `tx_done` appear
in the order they happened on air.

## Options considered

- **A mailbox to the interrupt.** The main loop posts commands and the interrupt runs them. Every
  command then has two code paths (with and without the mailbox), and the simulator, which has no
  interrupts, would run a different one than the chip.
- **Lock-free structures** for the queue and the radio state. Hard to get right, hard to test on
  the host, and the state machine touches several fields at once.
- **Short critical sections** (chosen): every command handler, and every main-loop write to shared
  core state, runs with the RADIO and timer interrupts masked.

## Decision

- `CriticalSection` (`src/core/critical_section.h`) wraps `PlatformHal::enter_critical()` and
  `exit_critical()`. The host link runs each command handler inside one. The nRF52840 port masks
  the RADIO and timer interrupts in the NVIC and raises `BASEPRI` to FreeRTOS's level, so the
  scheduler cannot switch to another task, and USB and the UART cannot interrupt, until the section
  ends. Without the `BASEPRI`, a section that the scheduler preempted kept the radio masked for as
  long as the other task ran: 70 to 140 µs measured with no command in flight. USB and the UART
  keep draining their buffers through the sections' short length (their FIFOs and EasyDMA buffers
  hold milliseconds).
- **Budget: at most 100 µs per section.** A strobe slot needs about 400 µs of work in a 1000 µs
  period, the RX end timeout carries a 200 µs margin, and timed transmissions are started by the
  timer hardware, so a section this short never makes a slot slip or a frame abort. Measured on the
  ItsyBitsy (development build, 64 MHz): 42 to 46 µs for every command (the dispatcher and the event
  encoding), 53 µs for a strobe's start. The first budget of 20 µs was a guess the measurement did not
  support; the sections are CPU time now, and that is what they cost.
- **One section per command; a `set_params` judges outside any section and applies in one.** The dispatcher
  takes its sections itself (`HostLinks` calls it outside any). A `set_params` is atomic (spec §4): it checks every
  TLV, in order, against a staged copy of the radio's params, which reads the radio's configuration and asks its
  port whether the chip can take a value (`RadioHal::check_gfsk()`, no side effect), and does all of that outside a
  section. The apply is one section of the busy check and the setter calls, which store intent and touch no SPI
  (ADR 0009); the `params_ack` echo is encoded after it and queued in a section of its own. Judging the 11 TLVs of a `gfsk_raw` setup took about 22 µs each, which as one section held the
  interrupts for 231 µs against the budget of 100. The apply section's length is measured on hardware with the
  development build's longest-section report.
- **`ack` before effect, reboot after drain.** A command's `ack` (or `error`) is queued inside its section before
  the effect it defers (a retune that waits for the frame in progress), so it precedes any event the effect raises.
  `soft_reset` and `enter_bootloader` queue their `ack` and set a pending reboot; the main loop performs it once
  the event queue and every link's staged bytes are empty and every link's transmitter has sent what it took (a
  UART DMA transfer, a USB FIFO), or after `REBOOT_DRAIN_MAX_MS`, because nothing inside a
  section waits for a link.
- **The budget covers the firmware that ships.** The `info` and `debug` log lines are compiled out at the
  release log level, and a development build at level 4 formats them inside the section that delivers a
  received frame (`rx … B on … Hz` and `rx end … us after sync`): that section holds the interrupts for
  167 to 175 µs on the `gfsk_raw` radio. It runs only while
  radio 1 listens, when radio 0 is idle (spec §1, no concurrent radios). A level 4 development build is a
  diagnostic build: it exceeds the budget and is not a measurement build. The measurement is taken with
  `make upload KITE_DEV=1 KITE_LOG_LEVEL=2`: the longest section is then 66 µs (a `set_params` TLV) after 335 s
  of scanning with 92 frames received and 6 aborts. The development build reports the code address where the
  longest section began and ended, so a value over the budget is mapped to its source with `addr2line`.
- Nothing inside a section blocks or waits. Encoding and link writes happen outside it.
- `CoreEvents` callbacks and timer callbacks already run in interrupt context, so they take no lock.
  They put `rx_frame`, `rx_abort`, `rx_start` and `tx_done` into the event queue in the order they
  happen; the single FIFO turns that into the order the host sees.
- The simulator's `enter_critical()` does nothing: it runs on one thread, so the same core code
  is correct there without a second path.

## Consequences

- One rule for all core state, the same on the chip and in the simulator, and no lock-free
  structure to verify.
- A command handler that grows past the budget delays the next strobe slot; the budget is a number
  measured on hardware, not a promise the compiler checks.
- Interrupt latency for the radio can grow by up to one section (at most 100 µs). The 802.15.4 profile
  tolerates that: the RX end timeout carries a 200 µs margin, and timed transmissions are
  started by the timer hardware, not by the interrupt.
