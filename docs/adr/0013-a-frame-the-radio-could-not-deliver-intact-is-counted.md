# ADR 0013: A frame the radio could not deliver intact is counted

**Status:** Accepted, amended by [ADR 0014](0014-the-end-capture-never-spends-time-between-two-strobe-slots.md) (when the capture is switched) · **Recorded:** 2026-11

## Context

On the nRF52840 the 802.15.4 receiver restarts by a hardware shortcut (END→START) as soon as a frame ends, into the
same receive buffer. The port's radio interrupt reads the events FRAMESTART and END as flags and the frame's bytes,
its SFD time stamp and its signal strength from registers that the next frame overwrites. When the interrupt is served
late, the events of two frames can be pending together, two ENDs merge into one flag, and the buffer can already hold
part of the next frame.

The port used to take FRAMESTART before END and to ignore a FRAMESTART while a frame was open. With the handler held
off past the next frame's PHR, frame N was delivered and the next frame's END later reached the core with no frame
open and was dropped there, counted nowhere, not even in `rx_ok`. On hardware, a co-processor receiving a train of
511 frames 1 ms apart reported 507 to 510 of them as `rx_frame` events, with `rx_ok` equal to the events delivered, no
`rx_overflow` and no `rx_abort`: whole frames missing without a count. A simulator does not show it, because it does
not model interrupt latency.

## Decision

- **Every received frame is either reported or counted as dropped.** A frame may never vanish without a count, and a
  frame is never delivered with another frame's bytes, stamp or level.
- **END before the next FRAMESTART.** The handler takes both flags together and decides the steps by a pure function
  (`model::rx_plan`): the END of the open frame first, then the next start. An END with no frame open, a FRAMESTART
  while a frame is open, and an END together with the next FRAMESTART each count the frame that cannot be delivered.
- **Delivered only if intact.** A frame is copied out of the buffer and delivered only if `model::rx_frame_overwritten`
  finds no sign of the next frame: the SFD capture still equals the frame's stamp, no later FRAMESTART is pending, and
  the clock capture of the END being delivered is not older than the stamp (the stamp was then taken after the next
  frame's SFD, and this END is the earlier frame's). The capture is hardware: a PPI channel from the radio's END event
  to a capture register of the clock timer, read after the handler saw the END flag. The rule reads END alone and does
  not depend on whether a frame's PHYEND comes before or after its END. Otherwise the frame is counted as lost.
- **The capture register is shared, and the two uses exclude each other by construction.** The clock timer's six
  capture/compare registers are all in use; the END capture takes the one of the clear-channel check's RXEN compare,
  which is armed only for a check. One class (`models::nrf52840::EndCaptureGate`) owns both uses: it is the only code that
  switches the capture's PPI channel or writes the register, so the order of the hardware steps is in one place.
  Arming the compare switches the capture channel off and reads the enable register back before the compare value is
  written; an END before the channel is off may land in the register and the compare value overwrites it, an END after
  is not captured and cannot move the compare. The capture is switched on again only when the compare is no longer
  pending: cancelled (`idle`, a new `receive`, a new transmission, a retune, a radio fault, a scan's hop all go through
  the port's one cancel step), or fired, which the port confirms by the compare event before releasing the register.
  A compare that is not confirmed stays armed and the capture refuses to start, so a fault leaves the capture off
  and frames are counted, never read against a compare. The invariant (check chain on implies capture channel off and
  register equal to the compare) is tested on a model of the register and the PPI channel, with an END before every
  hardware step of the arming and over randomly ordered sequences.
- **A frame whose END fell where the capture was off is counted.** The register then holds a compare value, an older
  capture or nothing of this frame, and a stale value later than the stamp would pass the check above. Switching the
  capture on writes a marker (the time of the call) into the register first. The frame guard reads the register only
  if the capture is on and the register no longer equals the marker, that is, only if an END since the capture was
  switched on wrote it. Otherwise the frame is counted lost (`on_frame_lost`), as a frame the handler cannot judge. A
  real capture equals the marker only if the END falls on the very microsecond of the switch-on, or on that
  microsecond again after the 32-bit clock wraps (every 2^32 µs, about 71.6 minutes, of listening with no new
  switch-on); that frame is counted lost too, the safe error. The capture is also switched on before the radio's events are cleared, so an END that
  sets its flag afterwards has a capture, and one before is cleared with the abandoned frame it belongs to.
- **How a lost frame is counted.** The port reports it to the core (`CoreEvents::on_frame_lost`) with the frame's own
  SFD time, so the session's times stay in order. The core counts it in `stats.rx_abort` and, when the host enabled
  `rx_abort` events, reports `rx_abort` with reason `no_end_after_sync`, the closest reason the specification has: the
  frame did not end as a frame the host can have. Nothing changes on the wire.
- **What the host ordered stays as the specification says.** A frame in progress that `idle` drops is not reported
  (specification §3.1 and §9); a profile change and a radio fault drop it the same way.

## Consequences

- On the strobe train (frames of 352 µs every 1000 µs) a frame is counted lost when the radio interrupt is held off
  808 µs or more after its END, or 968 µs or more after its FRAMESTART. Only a handler that serves frame N's
  FRAMESTART after frame N+1's END, 1160 µs or later, loses N without a count, and a handler held off past 968 µs at
  every frame of a train can also lose the frame after a counted one. These hold-offs are 8 to more than 11 times the
  100 µs critical-section budget of ADR 0005.
- A port that loses frames now shows them in `stats.rx_abort`, and a development build logs the longest interrupt
  latency it saw at FRAMESTART and END (`irq N us`) and the frames it lost (`lost N`), so a bench run tells a late
  interrupt from a frame the radio never received.
- The decision logic is tested on the host (`Nrf52840RxPlan`, `Nrf52840RxTrain`, `Nrf52840EndCaptureGate`), with the
  handler held off by every length and PHYEND from a symbol before END to a symbol after it; the register timing it
  assumes rests on the product specification and the port's comments, not on a measurement. The host tests cannot
  show that the PPI enable register read-back really orders the channel switch before the register write on the
  chip: that is the product specification's description of the PPI and the port's one `settle()` step.
- A retune clears the radio's events before it disables the receiver, so a frame abandoned by the retune whose END
  lands in the few register writes between the two is reported lost as well; the core may already have counted it
  (`forced_retune` or its end timer), so it can be counted twice, never missed.

## Considered options

- **Count only the paths the old ordering could reach.** Rejected: it leaves the shared-buffer and merged-END paths
  silent, and a frame with the next frame's bytes could still be delivered as good.
- **A dedicated `rx_abort` reason for an overrun.** Rejected for 0.8: a host handles the frame the same way as one whose
  end was not seen, so `no_end_after_sync` says enough without a new code.
- **Count every SFD in hardware** (a PPI channel from ADDRESS to a spare timer in count mode), which would close the
  last uncounted window. Not taken: it costs a PPI channel and a timer for a window far outside the budget.
