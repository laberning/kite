# Architecture

Kite is a set of raw radios behind the Bridle protocol: the host decides what to send and when, and
the firmware turns that into precisely timed radio operations. This page maps the code and states
the rules that keep its core portable.

## Source parts

| Part | Where | What it is |
|---|---|---|
| Bridle release | [`src/bridle/`](../src/bridle/), [`tests/bridle/`](../tests/bridle/), [`BRIDLE_VERSION`](../BRIDLE_VERSION) | The generated headers of the Bridle release the firmware implements ([specification](https://github.com/laberning/bridle/blob/bridle-v0.12.0/SPECIFICATION.md)); `BRIDLE_VERSION` names the tag, the commit and the hashes |
| Codec | [`src/core/codec/`](../src/core/codec/) | COBS, CRC-16/KERMIT, framing, every message body; passes every spec vector, both ways |
| Core | [`src/core/`](../src/core/) | Command dispatcher, event queue, host links, timers, strobe, idle scan and one state machine per radio; portable C++17 |
| Chip models and ports | [`src/models/`](../src/models/), [`src/ports/`](../src/ports/) | What each chip advertises and how long it takes, and the nRF52840 and SX1262 implementations of the hardware interfaces |
| Simulator | [`sim/`](../sim/) | The same core on simulated time and air: `kite-sim`, driven by the spec's conformance runner |
| Boards | [`platformio.ini`](../platformio.ini), [`src/boards/`](../src/boards/) | The four board builds; their pins are in [Boards](boards.md) |
| Loader | [`loader/`](../loader/) | The update loader, an image of its own in front of the application on every board: the logic that serves the update messages and stores, checks and validates an application (`loader_core.h`, `state_record.h`, `sha256.h`, `start_rule.h`, `loader.h`), the flash layout it shares with the application (`layout.h`, [ADR 0017](adr/0017-the-loader-and-the-application-share-a-fixed-flash-layout.md)) and its nRF52840 port (`loader/nrf52840/`, [ADR 0018](adr/0018-the-loader-serves-the-update-messages-and-never-hangs.md)); built by `make build-all`, sized by `make loader-size`, installed together with the application by `make loader-uf2` |
| Release files | [`scripts/release_files.py`](../scripts/release_files.py), [`scripts/combined_uf2.py`](../scripts/combined_uf2.py) | Per board the combined UF2 (loader, the record of the application, the application) and the application image behind Bridle's image header (`bridle.build_image()`); both are made from the same application build, so the image's SHA-256 is the one in the UF2's record. `make upload-uf2` copies the combined UF2 to a mounted bootloader drive (`scripts/upload_uf2.sh`) |
| Bench tools | [`scripts/`](../scripts/) | `bench.py` and `bench868.py` talk to a board over USB; `session_replay.py` replays recorded host sessions into the simulator |

The layers in detail follow.

## Layers

| Layer | Where | Contains | Builds on |
|---|---|---|---|
| Codec | `src/core/codec/` | COBS, CRC-16/KERMIT, framing, one decode/encode pair per message body. `encode_frame()` gives `COBS · 0x00`, as every vector's `wire` is; `encode_link_frame()` puts the `0x00` in front that every frame Kite writes starts with, in the application and in the loader (spec §2.2), so a noise byte before a frame is one dropped frame and not the end of the frame. The deframer takes an empty frame, such as that leading delimiter of the host's frames, for no frame and counts nothing | the host and the firmware |
| Core | `src/core/` | Wrap-safe time (`time.h`), the 802.15.4 and `gfsk_raw` PHY facts (`profile_802154.h`, `profile_gfsk.h`), the critical-section guard (`critical_section.h`), the longest-critical-section measurement of a development build (`critical_meter.h`) and when its report goes out (`report_schedule.h`), the counters (`stats.h`), the lock-free byte ring between an interrupt and the main loop (`byte_ring.h`), the single ordered event queue with its reserved reply slots and drop rules (`event_queue.h`), the host links with link selection, the message counter and the boot `ready` built for each link, which states whether the loader serves it (`host_link.h`, [ADR 0020](adr/0020-kite-states-per-link-whether-the-loader-serves-it.md)), the interface for validated radio commands (`core_commands.h`), the dispatcher with the spec's check order, one reply per command (`ack`), the atomic `set_params`, the pending reboot and the `ready` builder (`dispatcher.h`), the character time of a UART frame (`uart_timing.h`), the bounded busy-wait every port wait on a register is built on (`bounded_wait.h`), the logical timers on the platform's one alarm (`timer_queue.h`), the `log` events (`logger.h`), the strobe scheduler (`strobe.h`), the idle scan (`scan.h`), the `get_rssi` reply measurement that only a build with `KITE_RSSI_PROBE` runs (`rssi_probe.h`), one radio's state machine with the retune guard, the preamble and sync timers, receive and transmit paths (`radio.h`; on 802.15.4 a port passes the PHR length with `on_frame_start` and the core drops a frame below the host's `rx_min_psdu` without an event, counts it in `rx_short` and still lets it hold a retune and the scan, as [spec §4](https://github.com/laberning/bridle/blob/bridle-v0.12.0/SPECIFICATION.md#4-parameters-profiles-and-info-tlvs) describes), and the core that owns the radios and wires commands and events together (`kite_core.h`) | the host and the firmware |
| HAL | `src/hal/` | Interfaces only: `RadioHal` and `CoreEvents` (`radio_hal.h`, `core_events.h`), `PlatformHal` (`platform_hal.h`), `LinkHal` (`link_hal.h`), `SpiBus` (`spi_bus.h`: the wires of an SX126x radio) | the host and the firmware |
| Models | `src/models/` | A chip's radio as data and pure functions: `nrf52840_802154.h` (advertised radio, TX power steps, frequency register, reset cause) and `nrf52840_uarte_rx.h` (the UART receive path's buffers, byte count rules and loss count), `nrf52840_spim.h` (the longest a SPI transfer may take) and `sx1262_gfsk.h` (advertised radio, the modem and packet register encodings, the receiver bandwidth grid, the interrupt bits, the timing constants) | ports and the simulator |
| Simulator | `sim/` | Lockstep simulated time (`sim_clock.h`), the platform on it (`sim_platform.h`), host links with a bounded outbound buffer and a hold switch (`sim_link.h`), the air with frames of both profiles (`sim_air.h`), what every simulated radio shares (`sim_radio_base.h`), the nRF52840 802.15.4 radio (`sim_radio.h`) and the SX1262 `gfsk_raw` radio (`sim_gfsk_radio.h`) on it, the loader's flash with faults (`sim_flash.h`), the whole dual-band device with its core, its loader and its restarts (`sim_device.h`), the spec's control channel that drives it (`control.h`) and the trace writer (`trace.h`); `sim/main.cpp` is the `kite-sim` program | the core's HAL, the models |
| Ports | `src/ports/nrf52840/` | The nRF52840 implementation of the HAL: the platform with the 1 MHz `t_us` clock on TIMER3, the alarm, the critical section, the reset services (`platform.h`), who owns which peripheral, timer channel, PPI channel and interrupt level (`peripherals.h`), the UART link on UARTE1 (its write() takes nothing until two character times have passed since it took the transmit pin, `core::TxIdleGate` in `uart_timing.h`, spec §2.2) with EasyDMA reception that is never stopped and hands partial buffers over by a hardware byte count (`uarte_link.h`, the count in `uarte_rx_counter.h`, which the loader's link uses too; after an overrun the buffer being filled is held until it is full, so its commands wait for more input from the host or a reset; lost input is counted in `link_err`, once per report, and a host reset may count; [ADR 0015](adr/0015-the-uart-receiver-is-never-stopped.md)), the USB CDC-ACM link (`usb_link.h`), the radio with hardware-timed transmissions and the RSSI-based clear-channel check (`radio_802154.h`), the SPI bus of an SX126x radio with the hardware-timestamped DIO1 line, whose waits for BUSY and for the end of a transfer are bounded and fail the transfer, which the radio port reports as a fault (`spim_bus.h`) and the GPIO helpers and status LED (`gpio.h`) | the core's HAL, the models, the Adafruit core |
| Ports | `src/ports/sx1262/` | The SX1262 as a `RadioHal` over a `SpiBus`: the chip's command sequences, intent stored by the core's calls and run from the main loop, DIO1 edges turned into core events with their hardware timestamps, the clear-channel check and the signal reading taken on request once the receiver has settled (`radio_sx1262.h`); it is tested on the host against a scripted bus | the core's HAL, the models |
| Boards | `src/boards/` | One header per board: its name, its UART pins and its LED, and for a board with an SX1262 the radio's pins, as nRF pin numbers | the firmware |
| Loader | `loader/` | Three kinds of code, none using the Arduino core or the layers above beyond the codec's framing, the link interface and the board's pins. The **logic** is portable C++17 over a `Flash` interface (`flash.h`) and the framing of the codec: `LoaderCore` answers the commands of spec §3.3 (`hello`, `fw_begin`, `fw_data`, `fw_end`, `loader_exit`; any other command is `unknown_type`) and keeps no state besides the update in progress and the flash (`loader_core.h`), `Loader` runs it on a link, one command at a time and the next only after the reply has left (`loader.h`), `state_record.h` is the record in the state page that says which application is valid, `sha256.h` checks the stored image, and `start_rule.h`, `app_image.h` and `retained_request.h` decide after a reset between the application and the loader (the request, the record, the application's first words). An application is valid exactly when the state page holds a complete record and the stored image hashes to it, checked at every boot; `fw_begin` erases that page first and `fw_end` writes the record last, after the hash matched, so every interruption of an update ends with no valid application and the loader running. It runs on the host and in the simulator. The **layout** is `layout.h`: the loader, its state page and the application on each SoftDevice variant, written once and read by the code, the tests and (through `scripts/layout_header.py`) the build, which hands it to the linker as symbols. The **port** is `loader/nrf52840/`: the start-up code and vector table at the application start, `loader.ld`, the NVMC flash confined to a window (`flash_window.h`), a UARTE1 link at the application's pins and baud rate that receives continuously through two EasyDMA buffers with a byte counter and is polled instead of interrupt-driven (`polled_receiver.h`, the application's `UarteRxStream` behind a register seam), and the hand-over, which leaves `SCB->VTOR` at the MBR's table and moves the SoftDevice's interrupt forwarding to the application's table with `sd_softdevice_vector_table_base_set()`, as the Adafruit bootloader does for the loader. The application side is the command `enter_loader` (`Dispatcher`, `PlatformHal::enter_loader()`): it leaves a request in `GPREGRET2` and resets, and `enter_bootloader` keeps its meaning. The loader serves the UART only, so every `ready` of the application states `loader_link` for its own link (`LinkHal::serves_loader()`: the UART yes, USB no) and `enter_loader` on a link the loader does not serve is refused with `unsupported` before any `ack` ([ADR 0020](adr/0020-kite-states-per-link-whether-the-loader-serves-it.md)). A build reports `loader_entry` where a loader runs in front of it: the simulator does, and every board build does (`KITE_BEHIND_LOADER`, set by `scripts/pio_layout.py` for the application environments). An update by the loader assumes a bootloader that does not check a CRC of the installed image; the supported bootloaders store none ([ADR 0019](adr/0019-the-release-carries-the-loader-and-an-update-assumes-no-crc-check.md)). The loader reports a version of its own as its `fw_version` (`loader/loader_version.h`, a plain semantic version starting at 1.0.0, kept nowhere else): the loader never changes once it is on a board, so the version does not follow Kite's releases and is raised only when the loader's code changes. `scripts/loader_version_test.py` ties it to a hash of the loader's sources and layout, so a change to the loader without a new version fails `make script-test` | the core's codec and HAL interface for the logic; the SoftDevice API and device headers for the port; `src/ports/nrf52840/gpio.h`, `uarte_baud.h` and `src/boards` for the pins and the baud rate, `uarte_rx_counter.h` for the byte counter, and `src/models/nrf52840_uarte_rx.h` for the reception |
| Composition root | `src/main.cpp` | The Arduino entry points; the only file that names concrete ports and boards | the firmware |

The codec takes every message type, parameter id, error code and capability bit from
`bridle_protocol.h`, the header of a Bridle release, committed as generated in `src/bridle/` and
updated only by `scripts/bridle-update.sh`, so a code can only come from the specification.

## Layering rules

`make include-graph` checks them on every `#include`:

1. `src/core` includes only `src/core`, `src/hal`, the generated headers and the C/C++ standard
   library: never chip, Arduino or nrfx headers, and never `src/models`. That is what lets it
   build and run on the host.
2. `src/hal` includes only `src/hal`, the generated headers and the standard library.
3. `src/models` includes only `src/hal`, `src/core`, `src/models`, the generated headers and the
   standard library. The core reads chip facts through `RadioHal`, so a fact lives in one model
   and reaches both the port and the simulator.
4. A port under `src/ports/` never includes another port.
5. A board header under `src/boards/` names pins and ports only; `main.cpp` wires them up.
6. `sim/` implements the `src/hal` interfaces for the host and never includes a port.

The reasons for the split are in [ADR 0003](adr/0003-the-core-runs-on-hal-interfaces.md).

## Commands that wait and signal readings

Spec §2.2 lets a command wait behind a frame in progress or a transmission: it is acked at once and applied later. The
core keeps what a waiting command needs in the radio's state machine (`Radio::command_waiting()`): a retune and an
`rx_scan` behind a frame end with the frame, `rx_on`, `rx_scan` and `idle` behind a transmission end with it, and a
later `rx_on`, `rx_scan`, `idle` or `tx` overwrites the waiting one. A refused command never reaches the radio, so it
leaves the waiting one alone. The core tells a port to retune only once it knows the frame is over, so a port never
cuts off a frame the core has been told about; a frame a chip has detected but its port has not yet reported (the
rest of one main-loop pass on the SX1262, one critical section on the nRF52840) is not yet a frame to the core. While a
command waits, the dispatcher answers `get_rssi` with `radio_busy`.

A `get_rssi` that is not refused is handed to the radio's port (`RadioHal::request_rssi()`), which takes the reading
when its receiver listens on the frequency and settled, and reports it with `CoreEvents::on_rssi()`: the SX1262 port
from its main-loop `poll()` once `RX_ON_LATENCY_US` and `RSSI_SETTLE_US` have passed after `SetRx` (and the post-transmission
settle after a send), the nRF52840 port once its receiver has listened for the disable, the ramp-up and `RSSI_SETTLE_US` of the model (counted from the retune or the end of the frame sent with `then_rx`; from inside the call when the channel has been listened on for longer, else from its `poll()`), without any wait in the critical section. No
port keeps a reading: every request measures. The reply is queued when the reading arrives, so the core takes no
further command from the link until then (`CommandHandler::ready_for_command()`), which keeps the replies in the
order of their commands (spec §2.2). A port that cannot take a reading reports a radio fault, which answers the `get_rssi`
with `error(radio_fault)`; so does a reading still open at its deadline (`reading_deadline.h`: the profile's bound, the
port's reading time and a margin), and the radio is idle afterwards.

A scan hop that falls due while a reading is open waits for it, so a short dwell is extended once, by the time the
reading needs, and the scan then goes on with the next frequency of the list ([ADR 0010](adr/0010-a-signal-reading-is-taken-on-request-and-its-reply-waits-for-it.md)).

### Known limitation: a frame the chip has seen and the core has not

The core knows a frame is arriving only when the radio's port reports it. A `rx_on` that retunes without `force`, an
`rx_scan` or a scan hop that is handled between the chip detecting a frame and the port reporting it is carried out
at once and cuts the frame off, although [spec §2.2](https://github.com/laberning/bridle/blob/bridle-v0.12.0/SPECIFICATION.md#22-framing)
asks it to wait. The window is short and differs per port:

| Port | Window | Why |
|---|---|---|
| SX1262 | from the chip's DIO1 edge (preamble or sync word) to the port's next `poll()`, at most the rest of one main-loop pass: tens of µs when the loop is idle, a few hundred µs while the port runs a transmit or receive sequence | the port reads the interrupt word from the main loop |
| nRF52840 | from the SFD to the radio interrupt, at most one critical section (budget 100 µs, [ADR 0005](adr/0005-commands-run-in-short-critical-sections.md)) | a command runs with interrupts masked, and the frame's start event waits for them |

Neither the simulator nor a conformance scenario can reach it: the simulator reports every event at the instant it
happens, and the scenarios place commands away from a frame's start. A hardware run reaches it only by a command that
lands in the window by chance. The retune guard decides on the core's own knowledge of the frame. Closing the window
needs a "frame pending" question to the port; on the SX1262 a stale edge would make a waiting command wait for a frame
that never reports, so it is not done.

## The event queue and its reply reserve

One queue of 32 slots carries everything the host is told, in the order it happened. Replies are never dropped:
a command is taken only while `REPLY_RESERVE` (5) slots are free, and an event takes a slot only while the queue,
replies included, holds fewer than `EVENT_CAPACITY` (27) entries, so the reserve is never the events' to take, however
many replies the host leaves unread. `event_queue_depth` in `ready` is `EVENT_CAPACITY`: the most events kept, fewer while
replies wait ([ADR 0012](adr/0012-every-accepted-command-has-a-slot-for-its-reply.md)). What does not fit is dropped in
a fixed order and counted: a `log` (`log_dropped`), then the newest frame event (`rx_overflow`, reported by a later
`rx_overflow` event).

## Receiving back-to-back frames on the nRF52840

The shortcut `END -> START` restarts the receiver at the end of every frame, so the next frame's SFD stamps the clock
and starts the RSSI sample, and its PHR reaches the receive buffer, while the interrupt may still be reading the
previous frame. The next frame's SFD comes 160 µs after it starts, so for the 352 µs frames every 1000 µs of the io wake-up
train (spec vector `tx_io2g4_wake_strobe`, a 5-byte PSDU) the interrupt has 808 µs after a frame's end before it. ADR 0005's
critical sections are 100 µs at most (59 to 68 µs measured on the XIAO), so a frame is overwritten only after a hold-off
eight times that budget. The port still accounts for it:

- The interrupt reads `FRAMESTART` and `END` as flags and takes the steps of `models::nrf52840::rx_plan()`: the `END` of
  the open frame before the `FRAMESTART` of the next, so the next frame's start is never ignored (its `END` would then
  reach the core with no frame open and vanish).
- A frame is delivered from a copy of the buffer and only if no later SFD has stamped the clock, no later PHR has
  arrived and the clock capture of the frame's `END` (a PPI channel from `RADIO.END` to a capture register of the clock
  timer) is not older than the frame's stamp (`rx_frame_overwritten()`): a handler that took the stamp only after the
  next frame's SFD finds the `END` of the frame it delivers before that stamp. The rule reads `END` alone, so it holds
  whichever of `PHYEND` and `END` comes first on receive. Otherwise
  the port calls `CoreEvents::on_frame_lost()`, and the core counts the frame in `rx_abort` and reports it as an
  `rx_abort` event with reason `no_end_after_sync`, without restarting the receiver, which may be inside the next
  frame.
- A lost frame's `rx_abort` carries that frame's own SFD time, so it never comes after the `rx_start` or `rx_frame` of
  the frame that follows it.
- When the flags of two frames merge (the interrupt held off for nearly a whole 1000 µs period), the open reception has
  no `END` and the core's end timer counts it (`no_end_after_sync`).
- The residue is a frame whose `FRAMESTART` the handler serves only after the next frame has ended: 1160 µs on the
  strobe train, and in general the time from a frame's `FRAMESTART` to the `END` of the next. The handler then finds
  the next frame whole and delivers it, and the frame before it is gone without a count. Between 968 µs (the next
  frame's SFD) and that, the frame is counted lost, never reported with the next frame's stamp, signal level or bytes.
  A handler held off past 968 µs at every frame of a train can also swallow the frame after a lost one.

Every frame is therefore an `rx_frame` or counted in `rx_abort` (or `rx_fcs_bad`, `rx_short`) except that residue, and a host
that sums them against what a sender sent finds the difference. `tests/unit/nrf52840_802154_test.cpp` runs a 511-frame
train against a handler held off for every length, with `PHYEND` from a symbol before `END` to a symbol after it, and with the plan and
the check the port uses. A build with `KITE_DEV` also logs `irq <µs>`, the longest time the interrupt took to come for
a `FRAMESTART` or an `END`, and `lost <n>`, the frames the port reported lost, in its periodic `critical max` line,
the longest run of the TIMER3 and the RADIO handler, the longest slot gap and the radio's own count of a train's `END` events in the lines after it ([Testing](testing.md)).

The clock capture of an `END` shares its register with the clear-channel check's RXEN compare.
`models::nrf52840::EndCaptureGate` is the only code that switches the capture or writes the register: the capture is
off from before the compare is written until the compare has fired or been cancelled, and a frame whose `END` set its
flag while the capture was off is counted lost ([ADR 0013](adr/0013-a-frame-the-radio-could-not-deliver-intact-is-counted.md)).
The capture costs a transmission no time: a strobe slot armed at its earliest start has only the 20 µs the core allows
from its clock reading to the armed transmitter (every slot of the conformance carrier is armed within 6 to 9 µs of it), so the gate takes no
hardware step when the capture is off already, which it
is for every slot after the first, and a main frame with `then_rx` switches the capture on in the handler that ends it
([ADR 0014](adr/0014-the-end-capture-never-spends-time-between-two-strobe-slots.md)).

## The least gap between two strobe slots

The core arms a strobe slot from the handler of the slot before it, and asks for no start earlier than its clock reading
plus the radio's lead: the 40 µs ramp-up (`RAMP_UP_US`) and the 20 µs `TX_ARM_MARGIN_US` it allows from the reading to
the armed transmitter. On the nRF52840 the reading comes 2 to 5 µs after the slot's `PHYEND`, and the port has the
timer compare and the PPI chain armed 8 to 14 µs after the reading (6 to 12 µs of the margin to spare, never less than
`MIN_ARM_US`). A slot therefore goes out at its planned start when the gap to the slot before it (period minus
airtime) is at least 40 + 20 + (2 to 5) = **62 to 65 µs**.

Below that gap the port would not be wrong, it would be late: each slot starts at the earliest start, which is 60 µs
plus the reading delay after the end of the slot before it, so it falls behind its plan by the missing gap and the
lateness adds up along the train. The frame's countdown carries the start it really has. A slot that would start more
than half a period behind its plan is skipped and counted in `strobe_late` of `tx_done`, and the lateness starts again
from zero. At the shortest period the Bridle specification of 0.9 allowed, airtime plus ramp-up (a gap of 40 µs; 1320 µs
for a 32-byte template), a slot fell 22 to 25 µs further behind each time, so one slot in 27 to 31 was skipped. A
carrier of 433 slots of 32 bytes every 1340 µs (a gap of 60 µs) was just below the limit: on the bench the longest time
from a slot's end to the next slot armed reached 33 to 40 µs and the reference radio's `tx_done` reported `strobe_late`
6 to 7 of 433.

The bench count does not fit a reading 2 to 5 µs after `PHYEND`. At that gap a slot falls behind by the reading delay
alone, and a lateness growing 2 to 5 µs per slot passes half a period (670 µs) once in 135 to 336 slots, 1 to 3 times in
433. Seven skipped slots mean the slots fell behind by about 11 µs each on average, so the least gap on the bench is
nearer 71 µs. The reading delay has no direct measurement yet.

**What the port states.** `ready` carries `strobe_min_gap_us` 71 (`STROBE_MIN_GAP_US`), next to the `strobe_jitter_us`
of 5 µs, which describes a slot that goes out at its planned start and so holds for every period the dispatcher
accepts. A `tx` whose strobe leaves a smaller gap between two frames is answered `out_of_range` naming `strobe`
([spec §5](https://github.com/laberning/bridle/blob/bridle-v0.12.0/SPECIFICATION.md#5-tx-preamble-and-the-strobe)) and
nothing is sent. The hub's wake-up train leaves 648 µs, so nothing on the air changes for it. The conformance check Q4
sends a short train at exactly 71 µs and expects no late slot. The SX1262 port has no such limit: its radio advertises
neither `strobe` nor `at_time`, so it sends no slots and no timed frames, only one frame after a long preamble, and
states a gap of 0.

## Known points

- A transmission is armed by writing the TXEN compare and enabling the PPI chain afterwards (`arm_transmit_`). If the
  compare has already passed in between, the chain starts nothing and the port reports `FAULT_TX_DID_NOT_START`
  (`radio_fault`, detail 1) rather than a late start. Falling back to an immediate TXEN needs a bench validation first.
- The transmit-end count of a development build (`tx ends`) assumes that a transmission's `END` comes before its
  `PHYEND`. On the bench it matched: 427 of 427 frames.

## Toolchain

PlatformIO with the Adafruit nRF52 Arduino core, used for startup, USB CDC-ACM, the UF2 bootloader
and timing. Radio and timing peripherals are programmed through nrfx directly, and Bluefruit is
never started, so the SoftDevice never takes the RADIO, TIMER0 or PPI. The reasons are in
[ADR 0001](adr/0001-platformio-with-the-adafruit-nrf52-core.md).
