# ADR 0014: The END capture takes no hardware step between two strobe slots

**Status:** Accepted, amends [ADR 0013](0013-a-frame-the-radio-could-not-deliver-intact-is-counted.md) (when the capture is switched) · **Recorded:** 2026-11

## Context

[ADR 0013](0013-a-frame-the-radio-could-not-deliver-intact-is-counted.md) captures the clock at every received `END` through a PPI channel into the capture/compare register that the clear-channel check's RXEN compare also uses, and
has `EndCaptureGate` switch the channel. After it, a reference radio sending a carrier (a strobe of 433 frames of 32
bytes, period 1340 µs, scheduled with `at_time`) refused the command with `error(radio_fault)` and detail 1
(`FAULT_TX_DID_NOT_START`), where the previous firmware sent it; a strobe of 510 short frames sent at once was
unaffected.

The carrier's frames leave 1340 - 1280 = 60 µs between one frame's last bit and the next frame's start. The core arms
a slot from the handler of the frame before it and asks for no earlier start than its clock reading plus the radio's
lead: the 40 µs ramp-up and `TX_ARM_MARGIN_US`, the 20 µs it allows from that reading until the port has armed the
timer compare and the PPI chain that starts the transmitter. The carrier's gap equals that lead, so every one of its
slots is armed at the earliest start, with those 20 µs as the whole budget; the port's own plan keeps its compare at
least `MIN_ARM_US` (5 µs, four timer counts) after its own clock reading, and the compare fires only on equality, so a
chain switched on after the compare has passed starts nothing and the transmission ends in `FAULT_TX_DID_NOT_START`.
The strobe of the other check leaves about 600 µs and never arms at the earliest start. ADR 0013 put hardware steps into
this budget: the PPI write and read-back that switch the capture off in the port's one cancel step (every slot, between
the core's clock reading and the port's), and the clock read, register write and PPI write that switch it on in the
arming of a main frame with `then_rx` (between the compare write and the chain). Neither is reachable by the register
sharing itself (a slot never arms the compare), so the sharing is not what the strobe trips on; the steps are time spent
where there is none to spare.

## Decision

- **The capture takes no hardware step between two slots.** `EndCaptureGate::disable_capture()` does nothing when the
  capture is off already, which it is for every slot after the first. The start-up state is set by
  `EndCaptureGate::reset()`.
- **The capture is switched on once the frame is out, not while it is armed.** A main frame with `then_rx` switches it
  on in the `PHYEND` handler, after the shortcut chain is set for the receiver. The receiver is not listening before
  the disable that follows `PHYEND` and the ramp-up (at least `RAMP_UP_US`) are done, and no frame ends in less than the
  preamble, SFD and PHR (192 µs), so the first `END` is captured whenever the handler runs within the 100 µs budget of
  [ADR 0005](0005-commands-run-in-short-critical-sections.md). A handler held off longer finds no capture and counts
  the frame lost, the safe error of ADR 0013.
- **The use of the shared register stays exclusive.** The users of `TIMER3.CC[5]` are the check's RXEN compare, written
  only by `arm_compare()`, and the `END` capture, switched only by `enable_capture()`; the capture is off before the
  compare is written, is refused while it is armed and returns when it has fired or been cancelled (ADR 0013). A strobe's
  slots and its main frame use neither: only a first frame with `cca` arms the compare.
- **A development build measures the budget.** `slot gap N us/R` is the longest time from a slot's last bit to the
  arming of the next; `tx ends N of M` counts the radio's own `END` events in a hardware counter (TIMER4, fed by a PPI
  channel that is on from start-up and never switched, so it costs no transmission a step) against the frames the port
  armed, with the largest shortfall.

## Consequences

- The strobe's slot-to-slot path has the hardware steps it had before ADR 0013, plus a branch in the gate. How long the
  path takes shows in `slot gap`.
- The cause of the refused carrier is shown by the host model only as far as the step count: a test runs a strobe of 433
  slots and its main frame through the gate and counts the hardware steps. That the added steps were what the carrier
  tripped on is inferred from the bench: the carrier checks fail with them and pass without them.
- The first `END` after a main frame with `then_rx` is captured by the handler's step, not before it.
