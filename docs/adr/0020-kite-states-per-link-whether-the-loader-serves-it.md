# ADR 0020: Kite states per link whether the loader serves it, and refuses `enter_loader` where it does not

**Status:** Accepted, amends [ADR 0018](0018-the-loader-serves-the-update-messages-and-never-hangs.md) (the loader serves the UART only: the application says so per link and refuses `enter_loader` on the other) · **Recorded:** 2026-12

## Context

The loader serves the UART only ([ADR 0018](0018-the-loader-serves-the-update-messages-and-never-hangs.md)): it has no USB
stack, and a USB stack would not fit the loader's 32 KB reserve. The application is reachable over both links. A host on
the USB port that sent `enter_loader` got an `ack`, the board left USB for a loader it could not reach there, and only a reset
brought Kite back. The conformance runner did exactly that on the bench, because its loader checks are part of a default run.

Bridle 0.11 gives the application an info TLV `loader_link` and the rule that an application refuses `enter_loader` on a
link its loader does not serve (Bridle ADR 0020).

## Decision

- **A link says whether the loader serves it.** `hal::LinkHal::serves_loader()` is false by default; a port that the
  loader answers on overrides it. On the nRF52840, `UarteLink` is true (the loader polls the same UARTE1 at the same
  pins and baud rate) and `UsbLink` is false. The simulator's links say it per setting: link 0, the UART, is served
  unless `kite-sim --loader-links none` is given, link 1 never.
- **The `ready` is built per link.** `HostLinks::send_boot_ready()` asks a `ReadySource` (the dispatcher) for the boot
  `ready` of each link in turn, with that link's `serves_loader()`; it keeps each body to stage it again when a
  USB host opens the port. A `hello` is answered with the `ready` of the link it came on, which is the host link.
  `Dispatcher::build_ready()` adds `loader_link` exactly when the build has cap `loader_entry`.
- **`enter_loader` checks the link before it acks.** `HostLinks` hands each command to the dispatcher together with
  whether the loader serves the link it came on. After the magic and the cap, a link that is not served gets
  `error(unsupported)` naming the bit of `loader_entry`, and nothing reboots (Bridle ADR 0010).
- **The release names no scenario list.** USB runs and UART runs of the conformance runner use its defaults: the runner
  reads `loader_link` and leaves the loader checks out on USB.

## Consequences

- A board on the bench stays in Kite whatever host talks to it over USB; `enter_loader` over USB is an `error`, not a
  lost port. A host on the UART, such as the ESP32 that updates Kite, is unaffected.
- A new link type has to say whether the loader serves it. The default, no, can only withhold an update, never strand a
  board.
- `make conformance-sim` runs twice, with the loader serving link 0 and with it serving no link, each against its own
  expected results.
- Kite's `ready` grows by three bytes on every link; the largest `ready` stays within the event body.
