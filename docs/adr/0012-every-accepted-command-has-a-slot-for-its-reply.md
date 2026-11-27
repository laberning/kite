# ADR 0012: Every accepted command has a slot for its reply, whatever the host leaves unread

**Status:** Accepted · **Recorded:** 2026-11 · Refines the reply reserve of [ADR 0005](0005-commands-run-in-short-critical-sections.md) (the single ordered queue)

## Context

The event queue holds 32 slots for everything the host is told: replies (`ack`, `tx_done`, `error`, `rssi`, `stats`,
`ready`, `params_ack`) and events (`rx_start`, `rx_frame`, `rx_abort`, `log`, `rx_overflow`). A reply may never be dropped:
`push_reply()` returns `false` only when the queue is full, and its callers (the dispatcher, a radio finishing a
transmission) have nothing to do with a `false`, so a reply that finds no slot is a command whose answer never comes.

The queue guarded that with `REPLY_RESERVE` (5) slots, one reply to the command and, per radio, one `tx_done` and one
`error(radio_fault)`: a command is accepted only while that many are free, and events were kept to `EVENT_CAPACITY` (27)
events, counted without the replies. The two rules do not add up. Replies a host leaves unread sit in the queue
beside the events, so with five `stats` replies waiting, a `tx` accepted while 27 slots were free, and 27 events
following, the queue held 5 + 1 + 27 and the `tx_done` the transmission owed found no slot. The owed reply was dropped
without a trace.

## Options considered

- **Count the reserve against the events' share only when more replies wait than are reserved.** Keeps `event_queue_depth`
  events whenever the host has at most five replies unread, but the reserve is then shared with the replies it is meant
  for: five unread replies and a full share of events leave nothing for what an accepted command owes.
- **Refuse commands until the host has read the replies (a larger gate on accepting).** Does not help: the command was
  accepted legitimately, and the events arrive afterwards, from the radio's interrupt.
- **Let an event take a slot only while the queue, replies included, is shorter than `EVENT_CAPACITY`** (chosen).

## Decision

- **The invariant.** Every accepted command has a slot for its reply and for what it owes, whatever the host leaves
  unread. A command is taken while at least `REPLY_RESERVE` slots are free (`accepting_commands()`), and an event takes
  a slot only while the queue, replies and events together, holds fewer than `EVENT_CAPACITY` entries
  (`EventQueue::event_room_()`). The `REPLY_RESERVE` slots above that bound are therefore free of events at all times, and
  the replies of the commands accepted while they were free fit there.
- **What `event_queue_depth` means.** The `ready` message still reports `EVENT_CAPACITY` (27). It is the largest number
  of events the queue keeps, reached with no reply waiting; each reply waiting unread takes one of the slots from the
  events, so a host that leaves replies unread is kept fewer events than that, with the usual drop order for what does
  not fit (a `log`, then the newest frame event, counted in `rx_overflow`).
- **What is owed.** Per radio, one `tx_done` for the transmission in flight and one `error(radio_fault)`, and one reply
  to the command being taken: `REPLY_RESERVE` is that sum. A new radio or a new unsolicited reply raises it.

## Consequences

- A host that reads promptly sees no change. One that leaves replies unread keeps up to `REPLY_RESERVE` events fewer
  than before (the same host before could lose a reply instead).
- The bound is a property of the queue alone and is tested on it (`event_queue_test.cpp`): for every number of replies
  left unread, a command accepted while the reserve is free finds slots for everything it owes after any flood of
  events, and a long pseudo-random run of events, commands, owed replies and reads never refuses an owed reply.
- `event_queue_depth` is a ceiling, not a guarantee, while a reply waits unread. Whether the specification promises more
  is for the Bridle specification to say; the conformance runner and the simulator tests pass as they are.
