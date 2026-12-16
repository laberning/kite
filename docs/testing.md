# Testing

Kite is tested in layers, each catching what the one before cannot see. Every layer but the fuzzers
and the coverage report runs in `make check`.

| Layer | Where | What it proves |
|---|---|---|
| Codec vectors | [`tests/unit/codec_vectors_test.cpp`](../tests/unit/codec_vectors_test.cpp) | Every vector of the spec decodes to its fields, encodes to its bytes, and every invalid one is rejected |
| Unit tests | [`tests/unit/`](../tests/unit/), one file per core, model or port module | The module's rules, one test per rule, against fakes ([`tests/support/fake_hal.h`](../tests/support/fake_hal.h), the scripted SPI bus [`scripted_spi.h`](../tests/support/scripted_spi.h)); the shared io 868 setup is in [`io868.h`](../tests/support/io868.h) |
| Fault injection | [`tests/unit/sx1262_port_test.cpp`](../tests/unit/sx1262_port_test.cpp) | The SX1262 port on a bus whose BUSY sticks at the n-th transfer, for every n of the start-up, a receive, a received frame, a transmission and a clear-channel check: exactly one fault, no transfer inside a critical section, and an inert port afterwards |
| Radio diagram | [`tests/unit/radio_test.cpp`](../tests/unit/radio_test.cpp) | One table with a row for every arrow of the radio state diagram of spec §9, so code and spec cannot drift apart unseen |
| Loader tests | [`tests/loader/`](../tests/loader/) | The loader's logic ([`loader_core_test.cpp`](../tests/loader/loader_core_test.cpp): its `ready`, every refusal of `fw_begin`, `fw_data`, `fw_end` and `loader_exit` in the order of spec §2.2, the repeat of a lost chunk), its link ([`loader_link_test.cpp`](../tests/loader/loader_link_test.cpp)), the state record, SHA-256 against the standard's vectors and the start rule, and [an update that fails or loses power at every step](#the-loader-and-the-failing-flash) |
| Simulator models | [`tests/sim/`](../tests/sim/) | The simulated clock, links, air and radio behave as the spec's air model says (hop away mid-frame loses it, tuning in less than the sync lead before the SFD ends misses it, overlaps collide, a held link takes nothing) |
| White-box tests | [`tests/sim/whitebox_test.cpp`](../tests/sim/whitebox_test.cpp) | What no conformance check can observe on the running simulator: timers due in the same µs, the drift of a long strobe with a period that is no whole number of µs, at nanosecond resolution, the accounting of dropped events, which scan dwells hear every short wake-up train |
| Conformance run | `make conformance-sim` | The spec's own runner drives the simulated co-processor through every check and scenario, once with a loader that serves the link the runner is on and once with one that serves no link (`--loader-links none`, which the runner meets as a board's USB port) |
| Full-stack job | [`.github/workflows/fullstack.yml`](../.github/workflows/fullstack.yml), nightly | Home IO Control's own hub code, its Bridle driver and an emulated io device run against this repository's simulator, so a change here that breaks the hub (or the other way round) shows within a day; not part of `make check` |
| Fuzzers | `make fuzz-codec`, `make fuzz-dispatcher` | Nothing crashes, and the oracles below hold, on random input |
| Sanitizers | `make unit-test-asan` | The unit and simulator tests again under ASan and UBSan |
| Script tests | [`scripts/*_test.py`](../scripts/), `make script-test` | The build, bench and documentation scripts: the firmware version from git, the wait for the bootloader's port, the upload retries, the copy of the UF2 to the bootloader drive, the release files (the combined UF2 and the application image checked against each other and against Bridle's image reader), the Makefile's firmware flags, the bench tools, the session replay, the include-graph, link, prose and Doxygen checkers |
| Documentation gates | `make docs-link-check`, `make docs-prose-check`, `make doxygen-check` | Every link and anchor resolves; the pages and the sources name no git-excluded notes and no implementation plan; every file, type, member and function has its Doxygen comment |

The full-stack job is the one place where another project drives `kite-sim`. Home IO Control's suite
takes any Bridle simulator by path (`BRIDLE_SIM`), starts it as a child process and uses the simulator
control channel of the Bridle specification (§11.1, implemented in [`sim/control.h`](../sim/control.h)):
`advance` with `stop` to run it in lockstep with the hub's test clock, `air` to put the emulated
device's frames on the simulated air, and `air_log` to read what the radio sent. A change to
`sim/control.*` keeps to that section; the nightly run shows whether the hub still works over it.

The unit tests and the simulator tests are one binary. They are deterministic: no wall clock, no
sleeps, no unseeded randomness. Time exists only as the manual clock of the fake platform or the
simulated clock.

## The loader and the failing flash

The update loader (spec §3.3; its place in the code is in [Architecture](architecture.md#layers)) is tested on the host
before any board runs it, because its one safety rule, that an interrupted update never leaves a broken application
marked valid, cannot be shown by cutting power to a board at a few chosen moments.

**The flash model.** [`sim/sim_flash.h`](../sim/sim_flash.h) is the loader's `Flash` over memory with the behaviour the
rules rest on: an erase sets a page to `0xFF`, a write only clears bits, and a word written since its erase must not be
written again (`rewritten_words()` counts such writes and the tests expect 0). `inject_fault()` makes the n-th erase or
write go wrong, either as a failure the flash survives or as a power loss after which nothing works until the test
powers the flash up again, and in three ways each: nothing done, half done, all but the last word done. What a cut-off
operation did not finish holds a fixed pattern that is neither erased nor the old data, so no test passes by accident.

**Every step.** [`loader_interruption_test.cpp`](../tests/loader/loader_interruption_test.cpp) runs an update over a stored
application and lets every one of its erases and writes fail or lose power, in each of the three ways. After each, the
loader restarts on the flash the failure left and the test checks that the loader calls an application valid only
when the application area holds it in full with the hash its record names, and that the update then runs again from
`fw_begin` and succeeds with no word written twice. The test counts the operations of an uninterrupted update first,
so a change that adds a write adds its cases.

**The simulator's loader mode.** `kite-sim` boots through the loader's start rule: with a valid application it starts the
application, which is the same core whatever image was stored (it reports the firmware version the image's header
named), and with none it starts the real loader on link 0, over the flash model, announcing itself with its `ready`.
`enter_loader` makes the application ask for the loader across the reset. The spec's conformance run drives this
through the scenarios `enter_loader_and_leave_it` and `a_loader_answers_only_the_update_messages`, so `make conformance-sim`
checks the update messages against the simulator. The simulator's loader serves link 0, the
UART, and not link 1, the USB port, as a board's does, and the application states `loader_link` for each. `kite-sim
--loader-links none` makes the loader serve no link, so the run over link 0 meets what a run over a board's USB port
meets: the runner skips the loader checks and `enter_loader` is refused. `make conformance-sim` runs both, each against its
own expected results.

**What exists and what does not.** The loader's logic, the simulator's loader mode and `enter_loader` in the
application are tested as described. The loader's firmware for the nRF52840 boards (its UART, its flash writes, its
start-up and hand-over) is built for all four boards by `make build-all`, and `make loader-size` holds each to half its
reserve. What the host tests cover of it is what needs no register: the layout
([`layout_test.cpp`](../tests/loader/layout_test.cpp): areas in order, on pages, the reserve), the check on the application's first
words and the boot decision over the flash an update leaves
([`app_image_test.cpp`](../tests/loader/app_image_test.cpp), [`loader_boot_test.cpp`](../tests/loader/loader_boot_test.cpp)), the window the flash driver
confines itself to ([`flash_window_test.cpp`](../tests/loader/flash_window_test.cpp)) and the retained request
([`retained_request_test.cpp`](../tests/loader/retained_request_test.cpp)). The register code (NVMC, UARTE1, the hand-over) and
the board behaviour (the retained register across the bootloader, an update over the UART, an update cut by a power loss,
an image for another board) are checked on a board by hand: on the XIAO with the Wio-SX1262, three updates over the UART
at 1 Mbaud (1269 full-size `fw_data` frames, no retry), an update cut by a power loss that comes back in loader mode and
completes on the next try, and an image for another board refused; on the ItsyBitsy (S140 v6) Kite starts behind the
loader. Check L1 and the loader scenarios run on a board over the UART only (over USB the runner skips them, because the `ready` says `loader_link` 0)
([On hardware](#on-hardware)).

**The release files and the bootloader's CRC.** The host tests check the release files.
[`release_files_test.py`](../scripts/release_files_test.py) builds a release from stand-in images and reads the application
image back with Bridle's own reader (header fields, length, SHA-256), compares the application in the UF2 with the image's
body and the state record in the UF2 with the record of that body, and checks that a board or loader that was not built, or
a version longer than the header holds, refuses the release. An update over the wires assumes a bootloader that does not check
a CRC of the installed image, and no host test can show that of a real bootloader. It rests on the public source: in
Adafruit_nRF52_Bootloader's releases 0.5.0 to 0.11.0, `bootloader_app_is_valid()` (`bootloader.c`) compares a CRC over
`bank_0_size` bytes with the settings at every start only when the stored CRC is not 0, and no update path stores one
(`m_image_crc` in `dfu_single_bank.c`, and in `dfu_dual_bank.c` of 0.11.0, is set to 0 and never assigned; the UF2 write sets
the status to zero). A board installed by `make upload` or by UF2 therefore takes an update over the UART and starts after a
reset. Releases are cut with `make release-files`; run it after `make build-all`, and look at the notes it writes.

## What checks what

The checks are the spec's ([§11](https://github.com/laberning/bridle/blob/bridle-v0.11.0/SPECIFICATION.md#11-conformance)), implemented once in the runner
`bridle-conformance` (the Bridle wheel). Kite's own C++ tests never repeat a
check's pass criterion; they cover what a check cannot observe.

| Check or scenario | `make conformance-sim` | Kite's C++ tests as well |
|---|---|---|
| C1, C3, C5, C9 (link only) | yes | dispatcher tests: every vector, every check order stage |
| C12 (a delimiter in front of every frame) | yes: the simulator reports the delimiters in front of each frame | host link and loader link tests: every frame starts with `0x00`, the boot `ready` included; the idle-gap tests |
| Q1, Q2, Q3 (SFD, FCS, TX) | yes, on the simulated air | radio and simulator tests |
| Q4 (strobe) and the strobe scenarios | yes | strobe tests: both io vectors, late and skipped slots; white-box drift test |
| Q5, Q6, C2 (turnaround, retune guard, ordering) | yes | radio tests, one per rule |
| C4, C8 (overflow, debug text) | yes: the host stops reading, the simulator's link buffer fills | event queue tests; white-box accounting tests |
| Q7 (scan) | yes | scan tests |
| C7 (two links) | yes, on the simulator's second link | host link tests |
| Q8 (clear-channel check) | yes | radio tests |
| C6 (codec) | offline, in the runner | codec tests, against the generated vector header |
| Q9 (short frames) and the short-frame scenarios | yes: a strobe of 510 short frames and the bad-FCS scenario | radio tests: a frame below `rx_min_psdu` raises no event and counts in `rx_short`, and still holds a retune and restarts the scan hold; dispatcher tests: range, `unsupported` on `gfsk_raw`, reset by `phy_profile`; simulated radio tests: the PHR length reaches `on_frame_start` |
| C10 (single-radio activity) | yes: scenario `single_radio_activity` on the dual-band simulator | core tests: a command to one radio idles the other, and the radio addressed last receives |
| F1 (modem params) | yes (link only) | dispatcher tests: the setup vector, every range, `unsupported` on the wrong profile; model tests of the register values |
| F2, F3 (TX bytes, preamble) and the `gfsk_raw` transmit scenario | yes, on the simulated air | SX1262 model tests (the packet params count the preamble in bits); a white-box test of a 4096-byte preamble's airtime |
| F4 (RX) | yes | simulated radio tests: exactly `rx_capture_bytes` bytes, noise after a short frame, the capture ending `rx_capture_bytes` bytes after the sync word, collisions |
| F5, F6 (preamble timeout, retune guard) | yes | radio tests: the preamble rows of the spec §9 table; a white-box test of a sync timeout and a scan hop due in the same µs |
| F7 (scan) | yes | simulated radio tests (an `rx_on` during, after, and out of a preamble); a white-box test of 100 random scan phases |
| F8 (clear-channel check) | yes | simulated radio tests: the check's settle and ramp inside the start-latency bound |
| F9 (`then_rx` turnaround) | yes, in the simulator | scenario `gfsk_turnaround`; the SX1262 port's real turnaround is measured on the bench against the profile's bound |

**What the simulator and the host tests cannot see.** `make conformance-sim` runs the checks against Kite's simulated
radio, which does not run the nRF52840 port's register code, and the host tests run the port's decisions on models of
its registers, not its timing. A change to a port's radio code is therefore not done until Q8 and Q10 have run on
hardware (the Bridle conformance runner against a reference radio, see [On hardware](#on-hardware)). The simulator
never executes port code, so a regression in a port's arming path passes every host test and the simulator's
conformance run and shows only on the board: the conformance carrier of Q8 and Q10 sends 32-byte frames with the gap the reference radio states (1351 µs period for Kite's 71 µs), which arms every strobe slot within
6 to 9 µs of its earliest start, with the core's 20 µs arming margin and those few µs as the whole budget, where Q4's frames leave about 600 µs, so Q8 and Q10 are
the checks that fail first when time is spent between two slots. The host tests count the hardware steps of that path
(`Nrf52840StrobeThroughTheGate` runs a 433-slot strobe and its main frame), and a development build reports the time it
takes (`slot gap`, see the development-build fields below); read it after any change to `radio_802154.cpp`'s transmit
path.

## Reading `make conformance-sim`

The target builds `kite-sim` ([development.md](development.md#the-simulator)), runs the
runner against it and then lints the trace the run left. The runner prints one line per check and
scenario:

```text
Q4                                               PASS  510 frames every 1000.0 µs, drift 0.0 µs, main frame after 1036.0 µs
F2                                               PASS  sync word 57fd99 and 16 payload bytes at 38400 b/s
scenario short_strobe_slot_times                 PASS  1 event(s) as expected, 9 transmission(s)
```

A `FAIL` line names the rule that broke. A `SKIP` line says why. Q6, F6 and C10 have no criterion of
their own: each passes when the scenarios that cover it do. After the results the runner compares them
with [`tests/conformance_sim_expected.txt`](../tests/conformance_sim_expected.txt), which names every
check and scenario with its status, and for a skip the first words of the reason. Any difference is
printed as `differs from …` and fails the run: a check that turned into a skip, a scenario that went
missing, a new check nobody listed. Then `bridle-session check` reads the trace
(`build/sim/conformance.trace`) and prints one line per violation of the rules a trace can show:
message counter, replies, ordering, times, strobe accounting, forced retunes.

## Adding a check

A check is a specification matter, so it starts in the [Bridle repository](https://github.com/laberning/bridle):

1. Write the check in the conformance runner against the reference-radio interface (`bridle.air`), and
   add its row to the tables of the specification's README. Give the runner's own tests a stub that
   passes it and a bug that fails it.
2. Take the Bridle release the check belongs to with `scripts/bridle-update.sh` ([development.md](development.md#the-bridle-release)).
3. Run `make conformance-sim`. It fails until [`tests/conformance_sim_expected.txt`](../tests/conformance_sim_expected.txt)
   lists the check; add the line with the status the run prints. A check the simulator cannot pass
   is a finding about the core or the simulator, to fix, not a skip to list.

## Development builds

`make build KITE_DEV=1` builds a firmware for the bench. It sends every log level (check C8 needs
`log` events), measures the longest critical section ([development.md](development.md#firmware-on-the-bench)),
and accepts one vendor param that the spec leaves to vendors (ids `0x80` to `0xFF`):

| Id | Name | Value | Effect |
|---|---|---|---|
| `0x80` | `test_fcs_xor` | `u16`, little-endian | The FCS of the next frame the radio transmits is XORed with the value, then the param is 0 again. |

A conformance bench needs it on its reference radio: check Q2 sends a frame with a wrong FCS, and a
radio with a hardware FCS cannot send one on its own. The nRF52840 port computes the FCS of that one
frame in software and switches the hardware CRC off for it. It is a `set_params` TLV on a radio with
an 802.15.4 radio, applied atomically with the rest of its `set_params`, which is answered `radio_busy` while that radio
transmits. A release build, and a `gfsk_raw` radio (which has no FCS), answer it `unsupported`, so a runner that
finds the answer skips the check with the reason.

## On hardware

The commands below use the tools of the pinned Bridle wheel: `make tools`, then put `build/tools/venv/bin` on `PATH`.

The checks that need the air run on two boards: the device under test (DUT) and a reference radio,
both running Kite. The runner's `--ref-port` turns the second board into the air
([spec §11](https://github.com/laberning/bridle/blob/bridle-v0.11.0/SPECIFICATION.md#11-conformance)); every check is the one `make conformance-sim` runs, so a result on
the bench and one in the simulator mean the same thing.

**Set-up.** Two nRF52840 boards on USB, a few centimetres apart with their antennas facing (the radio
link must be strong: with the boards further apart the received level was about 40 dB lower and Q4, Q7 and Q8 failed for it), plus a
3.3 V USB-UART adapter that sends a clean 1 Mbaud (see [development.md](development.md#firmware-on-the-bench)) wired to the DUT's UART pins
([boards.md](boards.md#pins-of-each-board)): the adapter's RX to the board's TX, its TX
to the board's RX, grounds joined. Under WSL2 attach every USB device with usbipd first
([development.md](development.md#flashing-from-windows-with-wsl2)). Install the runner's
dependencies once: `pip install pyserial pyyaml`.

**Firmware.** Flash the **reference radio with a development build** (`make uf2 KITE_DEV=1 BOARD=…`):
check Q2 needs its param `0x80` (above). Flash the DUT with the build under test: a development build
for the first run, a release build for the second.

**Runs.** From the repository root. Name the boards by their `/dev/serial/by-id/` paths (the
`ttyACMn` numbers change at every reset), and give the runs the time USB needs
(`--boot-timeout-s 20`: a board that resets re-enumerates first).

**The loader checks over USB.** A Kite board build sits behind the loader and states device cap `loader_entry`. Its
`ready` also states `loader_link` for the link it goes out on: 1 on the UART and 0 on USB, because the loader serves
the UART only ([ADR 0018](adr/0018-the-loader-serves-the-update-messages-and-never-hangs.md),
[ADR 0020](adr/0020-kite-states-per-link-whether-the-loader-serves-it.md)). The runner reads it: over USB it skips L1 to
L4 and the scenarios that need the loader, with the reason, and sends no `enter_loader`; check C11 there confirms that
Kite refuses a correct `enter_loader` and reboots nothing. Over the UART they all run. A run over either link therefore
uses the runner's defaults, and a board on the bench stays in Kite.

```bash
DUT=/dev/serial/by-id/usb-Adafruit_ItsyBitsy_nRF52840_Express_…-if00
REF=/dev/serial/by-id/usb-Seeed_Studio_XIAO_nRF52840_…-if00
COMMON="--boot-timeout-s 20 --path-loss-db 35"

# The link checks over USB (the loader's are skipped), then over the UART (the adapter), where they run too. Add
# `--baud N` to a UART run when the DUT was built with KITE_UART_BAUD=N (a host or adapter that cannot run 1 Mbaud)
bridle-conformance --port $DUT --boot-timeout-s 20 --checks C1,C3,C5,C9,C11,C12,L1
bridle-conformance --port /dev/ttyUSB0 --checks C1,C3,C5,C9,C11,C12,L1

# The air-side checks, with the second board as the reference radio
bridle-conformance --port $DUT --ref-port $REF $COMMON \
    --checks Q1,Q2,Q3,Q4,Q5,C2,C4,Q7,Q8,C8

# C7, the two links: the DUT's USB port is --port, its UART is --port2. The binding lasts until a
# reset: after a UART run, reset the DUT through the UART (`soft_reset`) before one that starts on USB
bridle-conformance --port $DUT --ref-port $REF --port2 /dev/ttyUSB0 $COMMON --checks C7

# The same with a release build on the DUT, every check
bridle-conformance --port $DUT --ref-port $REF $COMMON --release-build
```

Then swap the boards' roles (the other board as the DUT) and run again. `--path-loss-db` is the loss
between the two antennas: measure it once (the reference radio sends at +8 dBm, the DUT reports
`rssi`; the difference is the loss; 35 dB with the boards 3 cm apart) and pass it. A value that is too low for the real distance makes Q8 fail with `expected error(channel_busy), got a tx_done`: the runner sends the carrier only that far above the threshold, and it arrives below it. C4 and C8 hold the
host's reading by dropping DTR while RTS stays high, which a USB co-processor sees and a UART does not, so they run
over USB; a close drops both lines and releases the board (spec §2.1).
Over USB the `boot_handshake` scenario is skipped (the port re-enumerates past its 2 s deadline); the
UART run judges it.

**Signal readings.** Check Q10 (802.15.4) and F10 (`gfsk_raw`) hold a port to the fresh `get_rssi` of spec §3.1: a
reading right after a retune, right after a send, on a channel listened on for a long time and during an `rx_scan`
must see a carrier that is on the air from the moment the command arrives. A board has no way to make that carrier for
a radio of the other band, so `--ref-cmd COMMAND` names a program that does: the runner calls
`COMMAND FREQ_HZ start` (it returns once an unmodulated or preamble-only carrier is on the air on that frequency) and
`COMMAND FREQ_HZ stop`, and names no board. The operator sets the carrier's level so that the DUT hears it 12 to 32 dB
above the check's threshold. The reply bound the checks judge against is the one in the §4 table of the Bridle release
the build is pinned to; while the table says "to be measured" the runner reports the slowest reply and does not judge it.

```bash
# Q10 on the ItsyBitsy (an 802.15.4 radio) with an external carrier on 2450 MHz and no reference board
bridle-conformance --port $ITSY --boot-timeout-s 20 --ref-cmd "$CARRIER_CMD" --checks Q10
# F10 on the XIAO with the Wio-SX1262 (its gfsk_raw radio) with the same hook on 868.95 MHz
bridle-conformance --port $XIAO --boot-timeout-s 20 --ref-cmd "$CARRIER_CMD" --checks F10
# Q10 with the second board as the reference radio (it sends the 802.15.4 carrier itself)
bridle-conformance --port $ITSY --ref-port $XIAO_PLAIN $COMMON --checks Q10
```

`$CARRIER_CMD` is whatever starts and stops a carrier in the lab (a program that takes the frequency in Hz and
`start` or `stop`); the repository holds none. F8 also needs to watch the air for what the DUT sends, so with
`--ref-cmd` alone it is reported as skipped or failed and never passes.

**Measuring the `get_rssi` reply.** The bound of spec §4 runs on the co-processor's own clock, from the arrival of the
command's last byte to the first byte of the reply being queued, so no host timing can measure it. A build with
`KITE_RSSI_PROBE=1` logs one warning line per reading it answers, `rssi t=<reply time> pass=<µs> prev=<µs>`, on the
board's `t_us` clock ([`rssi_probe.h`](../src/core/rssi_probe.h)); `pass` runs from the main-loop pass that took the
command to the reply being queued, `prev` from the pass before it. A command is complete only once its last byte is in,
so that byte arrived after the previous pass had read the link: `prev` is an upper bound of the span the spec means,
with the wait for the main loop in it, and exact for one command at a time. The build differs from a release build by
the probe's few lines and the log lines themselves (they are `warn`, which a release build sends too); nothing else
changes, and `make unit-test-probe` runs the whole suite with the probe compiled in. The script
[`rssi_reply.py`](../scripts/rssi_reply.py) drives the cases and prints the table:

| Case | What it asks | What makes it the worst case |
|---|---|---|
| `retune` | `rx_on` to the other frequency and `get_rssi` in one write | the reading is asked for in the same pass that starts the retune, so it waits for the receiver |
| `send` | a `tx` with `then_rx`, then a `get_rssi` timed by a feedback loop to land about 200 µs behind the end of the transmission on the board's clock; after a `radio_busy` answer another `get_rssi` follows at once, until the port answers a reading | the reading is asked as early as the radio accepts it; a command that lands inside the transmission is refused `radio_busy`, counted, and moves the next round's first ask later. The table counts the `radio_busy` answers and gives the time after the end of the transmission (median, 99th percentile, maximum, on the board's clock) at which the readings that followed a `radio_busy` were answered: how long the port answers `radio_busy` after a transmission, too long by at most the host's round trip between the last `radio_busy` and the next ask |
| `long` | a `get_rssi` after the radio listened on one frequency for 500 ms | the settled receiver, the fastest case |
| `scan` | an `rx_scan` over two frequencies with the shortest dwell (200 µs), then a `get_rssi` | the dwell is shorter than the receiver's start-up and settle on both radios, so the scan extends it once for the reading |
| `settled_carrier`, `retune_carrier`, `send_carrier`, `retune_delay` (802.15.4 only, with `--ref-port` or `--ref-cmd`) | the same carrier on the air before the command, read on a settled channel (the control), right after a retune, right after a send | correctness: every reading is first checked to have been taken with the carrier on the air for its whole span (the reference board's own window, moved to the host clock after the train ended; a `--ref-cmd` carrier from its `start` to its stop) and a reading that was not is counted apart as "carrier not on", never as blind; then a reading is blind when it is more than 6 dB below the settled median, and the table also counts the readings below the `tx_cca` threshold; at a bench distance where the carrier is weak only the first count says anything about the firmware. `retune_delay` asks twice after a retune, with the first reading in the retune's own write and the second after a host wait of 0 to 20 ms, and prints, for each wait, the level difference and the second reading's delay on the board's clock over the pairs the carrier covered |

```bash
make upload BOARD=itsybitsy_nrf52840 KITE_RSSI_PROBE=1            # the 802.15.4 radio
make upload BOARD=xiao_nrf52840_sx1262 KITE_RSSI_PROBE=1          # both radios; the SX1262 is radio 1
scripts/rssi_reply.py --port $ITSY --radio 802154 --rounds 500 --trace build/bench/rssi_itsy.trace
scripts/rssi_reply.py --port $XIAO --radio 802154 --rounds 500 --trace build/bench/rssi_xiao_nrf.trace
scripts/rssi_reply.py --port $XIAO --radio 868 --rounds 500 --trace build/bench/rssi_xiao_sx1262.trace
```

The last line of each run is the largest `prev` over every reading: the measured maximum. The bound the spec states is
that figure plus a margin the specification's owner chooses. The `send` row also prints the maximum over the readings
asked within 1 ms after the end of the transmission, which are the ones that wait for the radio. A PC cannot time a command to a few hundred µs over USB and its latency is unknown, so the `send` case does not
use a fixed delay: each round's `radio_busy` answer or reading (with its answer time against the transmission's `tx_done` on
the board's own clock) corrects the next round's delay, so the loop settles on the end of the transmission whatever the
latency. The table prints how many readings were asked within 1 ms behind the end and the worst `prev` among them; a
run in which that number is 0 did not measure "right after a send".
In the carrier cases the radio listens on the carrier's frequency and reports every carrier frame as an `rx_frame` event, so
the link is never quiet while the carrier lasts; the cases wait a fixed 10 ms after the carrier starts and match replies
by `cmd_seq`, they never wait for silence.

**Measuring the nRF52840 RSSI settle.** The 802.15.4 port samples the signal strength once the receiver has listened on
the commanded frequency for `RSSI_LISTEN_US + RSSI_SETTLE_US` of
[the model](../src/models/nrf52840_802154.h), counted from the retune or from the end of the frame sent with
`then_rx`; a channel listened on for longer is sampled at once. The product specification (v1.5, 6.20.15.9) gives
15 µs for the RSSI settling time after a signal level change and 0.25 µs for the sample period. A sample taken as soon
as the radio entered Rx read 8 to 10 dB low, so the settle was measured instead of taken from the datasheet.

A request that is not due when its command arrives is sampled on the next `poll()` pass, about 190 µs later, so a sweep
on the shipped design reads the settled level at every value from 0 to 800 µs and resolves nothing below one pass. The
measuring build therefore spins in `request_rssi()` until the request is taken (3 ms at most), which samples at the
settle exactly; it lengthens a critical section and is for measurement only, and the compiler refuses it without
`KITE_RSSI_PROBE=1`. `make release-files` refuses a build with either flag. The carrier is a second nRF52840 board (the reference) that sends a frame train on the new
frequency before the command. Per value of `N`:

```bash
make upload BOARD=itsybitsy_nrf52840 KITE_RSSI_PROBE=1 KITE_NRF_RSSI_SPIN=1 KITE_NRF_RSSI_SETTLE_US=N
scripts/rssi_reply.py --port $ITSY --radio 802154 --rounds 80 --ref-port $REF
```

The `retune_delay` case takes the pairs: per round reading A in the same write as the `rx_on` that retunes, reading B in
its own write afterwards (the board's clock puts it 0.27 to 21 ms later), both against the same carrier. The paired
difference A − B per round is the figure; a pair in which one reading fell in a gap of the carrier (|A − B| above 10 dB)
is set apart. A settled A matches B, a reading taken too early is lower. After the per-wait rows the script prints this
figure over every wait: the pairs within 10 dB, their mean and median A − B, how many read 2 to 10 dB low and how many
were set apart.

| `RSSI_SETTLE_US` | pairs | result |
|---|---|---|
| 0, 10, 20, 40, 80, 160, 320 | 16 each | 0 µs: median A − B −1 dB; 10 µs and up: median 0 dB, symmetric |
| 0 | 80 | mean −0.86 dB (pairs within ±10 dB); 12 of 80 pairs 2 to 10 dB low |
| 10 | 80 | mean −0.09 dB; 2 of 80 pairs 2 to 10 dB low |
| 15 | 80 | mean +0.26 dB; 0 of 80 pairs 2 to 10 dB low |

The settled level was −64 dBm (median) in each run. Together with the 60 µs of `RSSI_LISTEN_US`, 10 µs is the smallest
swept settle whose readings match the settled level on average (2 of 80 pairs still read low); the constant is that value plus 50 %, as for the SX1262's settle below: 15 µs,
which equals the datasheet's figure. The probe's own `pass`/`prev` maxima, which the same runs print, give the bound of
the reading time. The reading deadline takes the release's `GET_RSSI_REPLY_US` per profile as its bound, so `core::reading::BOUNDS_ARE_PLACEHOLDERS` is false.

The probe's `pass` and `prev` are spans of the main loop and say nothing about how long interrupts were masked. The
critical-section budget of [ADR 0005](adr/0005-commands-run-in-short-critical-sections.md) is measured by a development
build at the release log level, which reports the longest section it saw every few seconds as a warning
(`critical max N us in 0x… out 0x…`): `make upload BOARD=… KITE_DEV=1 KITE_LOG_LEVEL=2`, `log` enabled, and the cases of
`rssi_reply.py` run; leave the board running for 6 s after the last case so the largest value is reported. Add
`KITE_RSSI_PROBE=1` for both at once.

The same line reports the receive interrupt: `irq N us` is the longest time the RADIO interrupt took to come for a
`FRAMESTART` or an `END` (the time from the frame's PHR, or from its last bit, to the handler; a lower bound when two
frames' events were set together), and `lost N` the frames the port reported lost (`on_frame_lost`, counted in
`rx_abort`). A receiver that
misses frames of a train while `lost` stays 0 and `irq` stays far below the 808 µs between the strobe frames of the io
wake-up train is not losing them to the interrupt ([Architecture](architecture.md#receiving-back-to-back-frames-on-the-nrf52840)).

Each report is followed by three more log lines, because the first fills the 80 characters of a `log` event. A span
reads `longest us/runs`: the longest run in µs and how many runs were measured, so `0 us/0` is code that never ran and
`0 us/12` is code that ran 12 times in under a microsecond, the resolution of the `t_us` clock.

- `timer3 N us/R, cb N us/R 0x…`: `timer3` is the longest run of the TIMER3 interrupt handler, from its entry to its
  exit, the whole pass of the timer queue with the callbacks of the timers that were due; `cb` is the longest single
  timer callback in it and its address (`addr2line -e firmware.elf` names it). The handler runs only when an alarm
  fires: the timers of a frame's end and sync timeouts, a reading's deadline and the link timers are cancelled in
  normal operation, so a board that only sends reads `0 us/0`.
- `radio N us/R ev 0x…, slot gap N us/R`: `radio` is the longest run of the RADIO handler and the events it served in
  that run, as a bit set: 0x01 `FRAMESTART`, 0x02 `END`, 0x04 `PHYEND`, 0x08 `EDEND`, 0x10 `DISABLED`. `slot gap` is the
  longest time from the last bit of a strobe slot to the moment the next slot was armed, which is spent by the handler,
  the core and the port's arming between two frames. The core plans a slot no earlier than its own clock reading plus
  the radio's lead (the 40 µs ramp-up and the 20 µs the core allows for arming), so a slot whose gap after the frame
  before it is shorter than that lead plus the handler's time before the core reads the clock goes out late, and its
  lateness adds up over the train until a slot is skipped. The conformance carrier (32-byte frames every 1351 µs) leaves
  a gap of 71 µs, the least gap the port states, 11 µs over the lead; Q4's frames leave about 600 µs. The gap the port needs is in [Architecture](architecture.md#the-least-gap-between-two-strobe-slots).
- `tx ends N of M, short now S max L`: the frames of the last transmission train (a strobe or a single frame) against
  the `END` events the radio itself raised for them, counted by a hardware counter (TIMER4, fed by a PPI channel that is
  on from start-up) that the handler does not touch. `M` is the frames the port armed, `N` the ends
  counted, `S` the difference at the last frame's end and `L` the largest difference seen. `N` below `M` at the end of a
  train means a frame that the core counted as sent did not end in the radio.

- `uart lost N (overrun bytes M), flags overrun O framing F break B`: the bytes the UART receiver could not keep (the
  ring's overflow and bytes the byte counter saw that never reached a buffer), of which `M` are the bytes an overrun
  cost (every one, found when the buffer it belonged to ends), and the number of passes that found the UARTE's overrun,
  framing or break flag set, since boot (one flag stands for any number of errors between two passes). A link that
  loses nothing reads 0 in all five; any other value is input the host sent that did not arrive. Lost input is also
  counted in `link_err` of `stats`, once per report, and a host reset may count there: its boot output on the receive
  line raises framing or break errors. After an overrun the commands in the buffer being filled wait until the host
  sends more input or resets the board ([ADR 0015](adr/0015-the-uart-receiver-is-never-stopped.md)).

The lines are sent only while the host has `log` enabled: the first report 5 s after the host enabled `log`, whatever
the values are, and then one whenever 5 s have passed and a value has changed. The first report waits because a host
that enables `log` goes on configuring the radio and drops the events that arrive before its replies. The conformance
runner leaves `log` off on the reference radio and resets it when it starts, so read the reference's probes after a run
without resetting it, for longer than the 5 s: `scripts/bench.py listen --port … --no-reset --log --seconds 7`.

Each measurement is two reads of the `t_us` clock per run, so a run reads about 1 µs longer than it is. The two handlers
have the same priority and never run inside each other, so a span is that handler's own time. These fields are in
development builds only: `make release-files` refuses a build with `KITE_DEV=1`, and `make unit-test-dev` runs the suite
with the timer part compiled in.

The probe build carries only the measurement; a release build is flashed again for the
checks of the release.

**Lost frames.** Three effects make a frame the sender counted as sent go missing at the receiver, and
they have different causes. Measured by sending trains of frames from one board to the other and
counting every frame at both ends, 400 to 1500 trains per point.

- **Other traffic on the band.** Idle, a board reports the energy on a channel through `get_rssi`: with
  a Wi-Fi access point on channel 1 and the boards 3 cm apart, 2.5% of the samples on 2425 MHz
  (channel 15) were above −75 dBm and the peak was −50 dBm, on 2450 MHz 0.5% and −56 dBm, on 2475 MHz 0.1% and
  −45 dBm; inside the access point's channel bursts reached −32 dBm. Channels 15, 20 and 25 sit in the
  gaps between Wi-Fi channels 1, 6 and 11, but a gap is narrow (2425 MHz is 2 MHz from the edge of both
  channel 1 and channel 6), and a 40 MHz Wi-Fi network closes the gaps. A frame at about −55 dBm is
  lost 1.1 to 1.5% of the time on 2425 MHz, one at −47 dBm 0.22%, at −39 dBm 0.06%, at −27 dBm 0.03%. So the
  runner sends frames as strong as the reference radio can make them unless told otherwise
  (`--frame-level-dbm`).
- **The scan's windows.** A receiver locks onto a frame only after about 128 µs of its preamble and SFD
  (`RX_SYNC_LEAD_US` in [the model](../src/models/nrf52840_802154.h)). With a dwell of 1000 µs against a
  short train's frames 976.6 µs apart (the spacing of these measurements), some phases of the scan fit no
  frame's sync, and the next windows (3000 µs later, 72 µs off against the frames) are bad too, so 2.6 to
  3.3% of the trains were not heard at all, whatever the level and the channel; a model of the windows
  predicts 2.6 to 4.7%. From a dwell of 1250 µs none of 900 trains was lost. The vector's dwell is
  therefore 1500 µs, the simulator models the lead (so `make conformance-sim` fails on 1000 µs, which it
  could not before), and two white-box tests pin both numbers. The vector's hold is 8000 µs: a device's
  reply starts about 2.5 ms after the request ends, and the pause between two frames of one exchange can be
  longer; a hold only delays the hop on a channel that is carrying traffic.
- **A remaining floor.** At a strong signal on the quietest channel one frame in 3000 to 14 000 is lost
  without a trace: the receiver reports no frame start, no abort and no bad FCS, and the sender reports it sent
  and not late. Both boards behave alike in both directions, and the losses are spread evenly over a
  train. A single missing frame in Q4, Q7 or C8 is therefore a rerun, not yet a verdict; one that
  repeats on the same trial or channel is worth a look. Nordic's errata do not explain it: [110] (packets
  lost in 802.15.4 mode, avoided by disabling the radio after every packet) is listed for engineering A
  silicon only, and [254] concerns designs with an external front end.

**Reading the results.** A `FAIL` is a finding about the DUT or the bench; the line says which rule
broke. A `SKIP` that starts `a frame … ahead is sooner than the reference radio's command can reach`,
`two frames closer than …` or `the reference radio is not a development build` is a limit of the bench,
not of the DUT: it says what to change. The scenarios with air traffic are skipped: only the
simulator places frames to the µs. Timing a few µs apart is judged on the boards' own timestamps
(`t_us`), never on when a message reached the PC; Q8's start latency allows the link's latency on
top of the 1 ms of the spec, since the PC can only time the command, not its arrival.

**The critical section.** A development build reports the longest critical section it has seen as a
`log` event every 5 s (ADR 0005's budget is 100 µs); build it with `KITE_DEV=1 KITE_LOG_LEVEL=2` so the
value is the shipped code's. Run `scripts/bench.py listen --log` while the
reference radio sends the strobe to the DUT (`bench.py send --strobe` on the other board), and note the
largest value in the report. The report's own sections (copying the measurements, sending its log lines) are left out
of the measurement, so the value names the firmware's sections only.

Open: on the ItsyBitsy nRF52840 board the development build's critical-section report did not appear in four runs on
the firmware of protocol 0.8, although the image contains the reporter; the cause is not found. The XIAO nRF52840
board's figures on the same chip and code (59 µs and 68 µs) stand for the port.

**The independent confirmation** (spec §11, the first port of a profile): Q1, Q3 and Q4 are repeated
with a receiver that is not Kite. `scripts/bench.py` is the PC side:

```bash
scripts/bench.py listen --port /dev/ttyACM0 --sfd 0x56 --trace listen.trace   # Q1: which frames are reported
scripts/bench.py send   --port /dev/ttyACM0 --payload 01696f0a00fedcba123456000103 --trace c4.trace   # Q3
scripts/bench.py send   --port /dev/ttyACM0 --strobe --trace c5.trace          # Q4: the 510-frame strobe
```

`listen` prints every `rx_start` and `rx_frame` (also those with a bad FCS); `send` prints the `tx_done`.
Run beside an 802.15.4 sniffer, a VELUX remote (SFD `0x56`: must be reported) and any Zigbee
device (SFD `0xA7`: must not) settle Q1; the sniffer's capture of Kite's own transmission settles Q3
(SFD, FCS, payload) and Q4 (510 frames with the counter counting down by one from 509, 1000 µs apart,
then the main frame 1036 µs after the last). The trace files are in the format of spec §12.1:
`bridle-session check c5.trace` lints them. Write the findings into the bench record.

**Tests with one board, against a real system.** Three tests need no second radio, only a VELUX system
within reach of the board. `scripts/bench.py listen --scan` runs the idle scan of vector `rx_scan_io2g4_idle` and
prints each event with its channel, so a remote's frames show which of channels 15, 20 and 25 it uses. The
other two transmit, and Kite's scripts do not know an io frame: they are Home IO Control's
`scripts/bench/io2g4.py`, which uses the same bring-up (`bridle.benchkit`) and its `scripts/corpus/protolib.py`
for frames and crypto.

```bash
scripts/bench.py listen --scan --port /dev/ttyACM0 --trace scan.trace         # which channel, on real traffic
io2g4.py poll    --port /dev/ttyACM0 --dst 516B10 --src 82E900                # a status read behind the long train; needs no key
io2g4.py poll    --port /dev/ttyACM0 --dst 516B10 --src 82E900 --legacy-timing # the same with 512 frames, 976 563 ns, 1344 µs
io2g4.py execute --port /dev/ttyACM0 --dst 516B10 --open --key-file key.txt    # moves the device; the key is a file or IO_SYSTEM_KEY
io2g4.py respond --port /dev/ttyACM0 --node 516B10 --key-file key.txt          # a stand-in device on a second board
```

**The 2.4 GHz clear-channel check against a foreign train.** The check is an energy detect over 768 µs
(`EDCNT` 5, six periods of 128 µs, `EDSAMPLE` the peak), longer than the 648 µs gap between the frames of a
1 ms train of 352 µs frames, so it must find any phase of such a train busy. The wake strobe is such a train
(510 frames of 3 bytes, 1000 µs apart). One board repeats the strobe for about a minute; the other sends twenty
times behind the check, a pause apart, so it meets the train at many phases:

```bash
scripts/bench.py send --port /dev/ttyACM1 --strobe --repeat 100                          # the foreign train
scripts/bench.py send --port /dev/ttyACM0 --cca-threshold -75 --repeat 20 --pause-ms 300  # the check, meanwhile
```

The second command must end with `0 tx_done, 20 channel_busy of 20`, each `channel_busy` with a level at or above
the threshold. With the first board silent, the same command must end with `20 tx_done`. The detect's raw level
converts to dBm at one dB per count above −92 dBm (`ed_dbm()` in `src/models/nrf52840_802154.h`); Q8 checks
that the level it reports is plausible for its carrier.

`poll` prints `REPLY` with the device's answer and the time from the end of the request to the start of the
answer, `CHALLENGE` when the device wants authentication (it then sends nothing more), or `NO REPLY`.
`execute` prints `DONE`, `NO CHALLENGE` (the device did not accept the request), `NO CONFIRMATION` (the key is
wrong, or the answer was late) or `ERROR`, and the time on air from the end of the device's challenge to the start
of the answer, which travels from the PC over the link. `respond` on a second board answers both, so the two
commands can be tried before they are pointed at a real device.

`scripts/bench868.py` is the same for the 868 MHz `gfsk_raw` radio of the `xiao_nrf52840_sx1262` board:

```bash
scripts/bench868.py info   --port /dev/ttyACM0                       # the descriptors in `ready`
scripts/bench868.py send   --port /dev/ttyACM0 --preamble 1024       # a wake-up preamble, then the frame
scripts/bench868.py send   --port /dev/ttyACM0 --count 20 --io-frame 0b00010203c0ffee03c80000  # a valid io frame, 300 ms apart
scripts/bench868.py txtime --port /dev/ttyACM0 --runs 20             # measured against computed airtime
scripts/bench868.py listen --port /dev/ttyACM0 --detect-bits 16 --sync-timeout-us 250000  # receiver params other than the vector's
scripts/bench868.py cca    --port /dev/ttyACM0 --threshold -90       # transmit behind the clear-channel check
scripts/bench868.py soak   --port /dev/ttyACM0 --minutes 30
```

Each command takes `--dry-run`, which prints the commands it would send and opens nothing. Every
transmission is added to `build/bench/airtime.json` (per channel, in µs), so the bench record can say
what the run used. The tests of the script (`scripts/bench868_test.py`) run it against a scripted
co-processor in `make script-test`.

**Measurements that set the SX1262 model's constants.** A constant of `src/models/sx1262_gfsk.h` that the
datasheet only bounds is either measured with the commands above and a reference radio (the Heltec V3, driven
by `ref868.py` of Home IO Control), or says in its comment that it is a datasheet-level value. What was measured,
on a XIAO with the Wio-SX1262, 0 dBm, boards 1 to 2 m apart:

| Constant | Measured with | Result |
|---|---|---|
| `RAMP_UP_US` (646 µs), `tx_done`'s start | `bench868.py txtime --preamble 8,1024,2048,4096 --len 12,17 --runs 5`. The port reports a frame's start as the moment `SetTx` completed plus `RAMP_UP_US`, so `c` = (end − start) + `RAMP_UP_US` − airtime is what the chip took beyond the model. The command passes when `c` lies in 0 to 1.5 ms and varies by at most 215 µs (one preamble byte) across every combination | `c` 643 to 650 µs in all 40 transmissions, slope 208.33 µs per preamble byte, 17 against 12 bytes +1250 µs. The first transmission after boot took 10 ms longer until `init()` started the crystal at its end |
| `RSSI_SETTLE_US` (113 µs) | a V3 carrier (`ref868.py carrier --ms 40000`), then per value `make upload BOARD=xiao_nrf52840_sx1262 KITE_DEV=1 KITE_RSSI_SETTLE_US=N` and `bench868.py cca --threshold -90 --count 50 --gap-ms 100`; without a carrier the same with `--threshold -125 --count 100 --gap-ms 50`, which makes every check report its level | at −47 dBm: 50 of 50 checks busy with the level within 3 dB of the 100 ms reading from 50 µs up; 45 of 50 read the noise floor at 25 µs, 48 of 50 at 0 µs. On the noise floor: 48 and 37 of 100 checks below the floor's range at 0 and 25 µs, 1 at 50 µs, none at 75, 100, 200, 500 and 2000 µs, and the means (−110.5 to −112.4 dBm; −107.8 at 100 µs with a neighbour's frame in the run) agree with the 2000 µs mean (−111.2) to 1 dB. One reading varies by 20 dB at any dwell, so the criterion is the share of readings below range and the mean. The constant is 75 µs plus 50 %. No carrier near −90 dBm could be made |
| Start latency (spec §5) | a development build logs `tx on air N us after the command` | command to first preamble bit 852 / 853 / 988 µs (min / median / max, 30 sends) without the check, 1185 / 1223 / 1231 µs with it at the earlier 100 µs settle; at the 113 µs settle (20 sends each) 858 / 858 / 994 µs without and 1226 / 1231 / 1274 µs with it; the spec allows 1 ms and, for the check on `gfsk_raw`, 3 ms |
| `preamble_detect_bits` (16, set by the host) | `bench868.py listen --freq … --detect-bits N --seconds 600 --stats` on a quiet bench | 8 bits: 230 false preambles a minute; 16 bits: 2 to 4 a minute (28, 19 and 36 in 10 minutes on the three channels); 24 and 32 are refused (the detector must be shorter than the 24-bit sync word) |
| `sync_timeout_us` (250 000 µs, set by the host) | `bench868.py listen --scan --decode --sync-timeout-us N`, 20 V3 frames with a 1024-byte preamble on each of the three channels | idle scan: 38 of 60 received at 20 000 µs (the receiver gives up 20 ms into a 213 ms preamble, hops on and misses the sync word), 59 of 60 at 250 000 µs. On one frequency both settings received 99 of 100, at 20 000 µs with about 10 `rx_abort` events per frame |
| `RX_END_MARGIN_US` (3000 µs) | the development build logs `rx end N us after sync, told M us later`; 216 frames from the V3 | the end edge arrives 9731 to 10 318 µs after the sync edge (nominal 10 000), the port tells the core 361 to 415 µs after the edge; a 500 µs margin aborted 14 % of good frames |
| `RX_ON_LATENCY_US`, `POST_TX_SETTLE_US` | not measured | datasheet-level values |

`tests/corpus/sessions/` holds the sessions Home IO Control's driver records against a scripted
co-processor on the 868 MHz band (boot and configuration of the dual-band board, an authenticated
exchange, a start frame behind the long preamble) and one recorded on hardware: `bridle_868_hardware_phantom_exchanges`, the boot of a XIAO with the Wio-SX1262 and four exchanges of an ESP32-C3 host to phantom nodes (2026-12-04). `make session-replay` sends the commands of each
into the simulator and compares what it answers with what the recording's co-processor answered: the
kind of every reply and the values `params_ack` applied. Events that depend on the air (`rx_frame`,
`rx_start`) are not compared. A recording of a host test pins what the host sends, not what a real board does, so
it is no replacement for the bench; the hardware recording shows what the board answered then, and the replay compares the simulator's replies with them. The files are copies of Home IO Control's `tests/corpus/sessions/bridle_868_*.yaml`;
after a change of the 868 MHz setup there, copy them again and run `make session-replay`.

A recording is a conversation with a real co-processor, so it is migrated to a later protocol version, not recorded
again: `build/tools/venv/bin/bridle-session migrate FILE` rewrites one file in place and a file already at the
current version is left alone. A trace becomes a recording with the package of the release it was taken with, and
is migrated afterwards. The rules, the `migrated` block and what a refusal means are in the specification's
[traces and session recordings](https://github.com/laberning/bridle/blob/bridle-v0.11.0/SPECIFICATION.md#121-traces-and-session-recordings).
`make session-replay` plays every recording whose protocol version the host rule accepts and prints each one it
refuses as `SKIPPED` by name, with a `skipped: N` line at the end; a release is cut only with `skipped: 0`.

The firmware ids in the table below (`0.0.0-dev+g…` and the commits named in its cells) name development builds from before
this repository's first commit; they cannot be checked out.

| Run | Date | DUT build | Result | Notes |
|---|---|---|---|---|
| ItsyBitsy as DUT, XIAO as reference, release | 2026-10 | release, `0.0.0-dev+gf3a75d3` | C1 to C5, C9, Q1 to Q5, Q7, Q8 pass; C8 skipped (a release build sends no log events for that traffic) | `--release-build`, reference radio a development build, over USB |
| ItsyBitsy as DUT, XIAO as reference, development | 2026-10 | development | Q1, Q2, Q3, Q5, C2, C4, Q8, C8 pass; Q4 and Q7 pass in 3 of 3 runs | over USB, boards 3 cm apart, 35 dB path loss; a frame lost at random (C4, Q3) in one run of 8 checks |
| XIAO as DUT, ItsyBitsy as reference, release | 2026-10 | release, `0.0.0-dev+gf3a75d3` | the same checks pass; param `0x80` answered `unsupported`; no log level seen with `log` enabled | `--release-build`, over USB; the UART needs a 1 Mbaud peer and is not part of this run |
| XIAO as DUT, ItsyBitsy as reference, development | 2026-10 | development | C1 to C5, C7 to C9, Q1 to Q3, Q5, Q8 pass; Q4 and Q7 pass in 4 of 5 runs | over USB, plus the UART at 921600 baud; the failures are one missing frame (the remaining floor) |
| UART link checks (C1, C3, C5, C9) and C7 over the adapter | 2026-10 | development, `KITE_UART_BAUD=921600` | pass, with `boot_handshake` | run at 921600 because an earlier 1 Mbaud failure was blamed on the adapter, which that run's USB probes may have caused; the 1 Mbaud UART is in the next row |
| Home IO Control on an ESP32-C3 as host, XIAO as DUT | 2026-10 | release, `0.0.0-dev+gba21ebf`, UART at 1 Mbaud | `hello`, `ready` and the configuration commands answered in 11 of 11 resets of the host, link errors 0; the XIAO also answered at 460800 and 921600 (development builds); the host's boot trace passes `bridle-session check` except for the first `hello`, which gets no reply because no reset line is wired | over the UART, ESP32-C3 SuperMini on GPIO21/GPIO20; the ItsyBitsy replayed a wake strobe and a captured KLR 200 frame, and the host received both (rssi -36 dBm); with the host polling, the ItsyBitsy recorded its strobe (256 frames, counter counting down, CRC ok) and main frames, and the recording passes `bridle-session check` |
| ItsyBitsy as DUT, XIAO as reference, development, the measured wake train | 2026-10 | development, `0.0.0-dev+gd60a43b` | Q4 passes (510 frames every 1000.0 µs, main frame after 1036.0 µs); `strobebench` 20 runs, 1 frame lost in 10 220; scan dwell, 900 short trains each at 1000 µs frame spacing: 1000 µs lost 140 whole trains, 1250 and 1500 µs none; `poll` against `respond` 3 of 3 replies; `execute --open` against `respond` 20 of 20 `DONE`; `listen --scan` shows frames of all three channels | over USB under WSL2, boards close together, `--path-loss-db 35`; the `execute` answer began 20 to 32 ms (median 24 ms) after the challenge ended; the scan runs lost 0.5 % of frames, mostly on 2425 MHz, the remaining floor |
| XIAO with the Wio-SX1262 as DUT, ItsyBitsy as reference, development | 2026-10 | development, `0.0.0-dev+g5257dea` | Q1, Q2, Q3, Q5, C2, C4, Q8 pass in 4 of 4 runs; Q4 in 4 of 4; Q7 in 3 of 4 (one strobe frame missing, the remaining floor) | over USB, boards close together, `--path-loss-db 35`; the 2.4 GHz checks with the SX1262 radio configured |
| 868 MHz transmit: XIAO with the Wio-SX1262 to a Heltec V3 | 2026-10 | development | a 12-byte io frame (source `C0FFEE`, preamble 48 bytes, 0 dBm), 20 sends on each of 868.25, 868.95 and 869.85 MHz: the V3 logged 20 of 20 on each, byte for byte | `bench868.py send --count 20 --io-frame …`; the V3 decodes the frame and checks its CRC before it logs it |
| 868 MHz receive: Heltec V3 to the XIAO with the Wio-SX1262 | 2026-10 | development, commit `14fa859` | 50 frames on 868.95 MHz at 16-bit detection: 49 and 50 received and decoded in two runs | `ref868.py tx --preamble 48 --count 50`, `bench868.py listen --decode --detect-bits 16` |
| 868 MHz transmit time and clear-channel check | 2026-10 | development, commit `20ae6a9` | `c` 643 to 650 µs over 40 transmissions; no carrier: 20 of 20 sent, carrier of −47 dBm: 20 of 20 `channel_busy` (level −46 dBm) | `bench868.py txtime`, `bench868.py cca --count 20`; the measurements above |
| Not run | | | | the 868 MHz retune guard and idle scan against the reference radio, the 868 MHz radio behind a UART host, a soak, and Q1, Q3 and Q4 against the independent sniffer |

## Bench record

What the hardware runs found, on a XIAO nRF52840 with a Wio-SX1262 wired to it with jumpers (D1 to D5,
D8 to D10, 3V3 and GND; stacked on the XIAO, the module left the UART on D6 and D7 without data in
either direction) and the kit antenna, 0 dBm, a Heltec V3 running Home IO Control as the reference radio 1 to 2 m away, and an
ItsyBitsy as the 2.4 GHz reference radio. Builds are development builds of `xiao_nrf52840_sx1262`; a
result names the check it answers. The commands are under [On hardware](#on-hardware).

| Date | Check | Result |
|---|---|---|
| 2026-10-04 | Flash and `ready` | `make upload` succeeded on the second run; `ready` reports chip `nrf52840_sx1262`, two radios, radio 1 `gfsk_raw` 863 to 870 MHz, TX −9 to +22 dBm, `max_payload_bytes` 147, the capabilities of the model, no `radio_fault` |
| 2026-10-04 | C1, C3, C5, C9, F1 over USB | pass; `rx_bw_hz` is acknowledged as 117 300 Hz |
| 2026-10-04 | F2, TX bytes | 20 of 20 frames per channel (868.25, 868.95 and 869.85 MHz) received by the V3, which decodes the frame and checks its CRC with its own driver; every line is byte-identical to the frame sent |
| 2026-10-04 | F3, preamble length | 40 transmissions at preambles of 8 to 4096 bytes: the time from `SetTx` to the end of the frame, minus the model's airtime, is 643 to 650 µs for every preamble and both frame lengths (spread 7 µs); the chip sends 208.33 µs per preamble byte. This is the chip's timer measured by the XIAO's, which come from the same family of crystal. An independent measurement with a software-defined radio is open |
| 2026-10-04 | F4, receive | 50 frames from the V3 on 868.95 MHz: 49 and 50 of 50 received, 48 bytes each, `crc` `not_checked`, all decoded by the host's `find_uart_probe` |
| 2026-10-05 | F7, scan | 30 frames with a 1024-byte preamble per channel from the V3: 30, 30 and 29 received, 89 of 90. The lost frame left no `rx_start` and no `rx_abort`: the receive floor that 2.4 GHz shows too |
| 2026-10-05 | F6, retune guard | `tune` 100 ms into a 1024-byte preamble: 10 of 10 rounds received the frame on the old frequency and answered the `tune` without an error |
| 2026-10-05 | F8, clear channel | no carrier: 20 of 20 transmitted; carrier at −47 dBm: 20 of 20 `channel_busy` with the level −46 dBm against the radio's own −47 dBm |
| 2026-10-05 | 2.4 GHz after the second radio, with the development build at log level 2 | four runs of C2, C4, Q1 to Q5, Q7, Q8 at `--path-loss-db 55` against the ItsyBitsy: three fully green, one with a single missed frame in Q7 (the receive floor) |
| 2026-10-05 | Critical sections | 66 µs after 335 s of scanning on radio 1 with 92 frames received and 6 aborts, at log level 2; 167 to 175 µs at log level 4, where the `info` and `debug` lines are formatted inside the section (ADR 0005) |
| 2026-10-05 | UART host handshake | an ESP32-C3 host on D6/D7 at 1 Mbaud, 10 of 10 resets of the host with the XIAO freshly reset and its USB untouched: `ready` accepted, radio 1 selected, the 868 configuration acknowledged, no `link_in_use`, no link errors, no resync |
| 2026-10-05 | Passive receive through the host | the V3 sent 17 frames with a 1024-byte preamble on each channel: the host's trace holds 51 of 51 `rx_frame` events that decode to the frame |
| 2026-10-05 | Hub on air, default wake-up preamble (1024 bytes) | a command to a `low_power` phantom: the V3 logged each of the three tries of the command and each of the three of the poll that followed. The host's send-to-`tx_done` time minus the airtime in the `tx_done` timestamps (the co-processor's own clock) is 4.1 to 4.3 ms for the 6 tries made before any command reached the host over the API, and 7.3 to 12.3 ms (median 8.3, 93 tries in three boots) for the tries made after one, with nothing streamed over WiFi in either; about 1.2 ms of it is the start latency and about 1 ms the UART. The host's cost after an API command is not isolated. No link timeout, no resync |
| 2026-10-05 | Hub on air, `low_power_wake_preamble: 4096` | the same command: the V3 logged each of the two tries the engine sent; the engine stopped after two tries (2776 to 2799 ms against the 2500 ms budget); the send-to-`tx_done` time minus the airtime was 4.1 to 4.3 ms before any API command (4 tries); no link timeout, no resync. With the host's log streamed over WiFi at the same time the figure was 7 to 9 ms |
| 2026-10-05 | Soak, 1 hour, an ESP32-C3 host with phantom devices | 3700 s of the host's trace from its boot: `link_err` 9 at the first and at the last of 62 `stats` answers, `rx_overflow` 0, `tx_err` 0, `log_dropped` 0, one `ready`, no resync, no `radio_fault`, no `error` event; `rx_ok` 57 to 160, `rx_abort` 34 to 160 (noise preambles). The session linter reports one `counter` gap (event 184, a `rx_start(sync)`, missing between 183 and 185); the host's own gap counter reads 0 afterwards, so the host received it and only its line is missing from the USB serial log. The gap lies 20 s after the co-processor's 32-bit µs clock wrapped |
| 2026-10-05 | `link_err` across host boots | ten boots of the C3 (an upload and nine resets over USB) after the soak's last `stats`, read a minute or more into some of them: the counter read 9, 14, 18, 20 and 21, a rise of 1 to 2 per boot where two readings are one boot apart (20, 21), and it stayed constant inside every run (20, 20, 20 and 21, 21, 21 over a minute; 9, 9 over the soak's hour). The rise is not attributed to a cause |
| 2026-10-24 | Protocol 0.5 on the boards, 2.4 GHz: `conformance.py` over USB, an ItsyBitsy (release build) as the DUT and the XIAO (development build) as the reference radio, `--path-loss-db 35`, then the roles swapped | C1, Q1, Q2, Q3, Q4, Q5, C2, C3, C4, C5, Q7, Q8 and C9 pass in both directions; the first run's Q4 saw 509 of 510 frames and passed on two reruns (the single lost frame of the remaining floor above); Q2 is skipped with the ItsyBitsy as the reference radio (a release build has no param `0x80`); C8 is skipped on both (the traffic sent no `log` event); the scenarios that need frames placed to the µs are skipped, as on every bench |
| 2026-10-24 | The longest critical section after a `gfsk_raw` setup (`bench868.py listen --log`, XIAO development build at `KITE_LOG_LEVEL=2`) | 59 µs (budget 100 µs, ADR 0005), the first `log` report after the `set_params` of the setup and the `rx_on` |
| 2026-10-24 | A Home IO Control hub on an ESP32-C3 over the UART (protocol 0.5, `bridle_trace`) against `io2g4.py respond` on the ItsyBitsy | the status read of each poll and an authenticated `EXECUTE` and `STOP` were answered; `bridle-session check` on the hub's trace: no violation; link: 0 resyncs, 0 link errors, 0 counter gaps, 0 stale replies, 0 errors to unawaited commands. With the XIAO still bound to USB from a PC run the hub reports `link_in_use` and names the cause |
| 2026-10-24 | The 868 MHz radio behind the C3 with two phantom devices | boot, then four exchanges of three tries each (a name and a status request to each of an always-alive node behind a 48-byte preamble and a low-power node behind the 1024-byte wake-up preamble): the 12 `tx` were each answered by one `tx_done`; the trace was the corpus session `bridle_868_hardware_phantom_exchanges` until the recording of 2026-12-04 replaced it. The Heltec V3 on 868.95 MHz, in a second boot of the same set-up, logged all 12 tries byte for byte (3 × status and 3 × name to the always-alive node, 3 × name and 3 × status with the low-power flag to the other) |
| 2026-10-24 | 868 MHz `then_rx` turnaround (the bound is 1000 µs): the V3 sends a preamble for 9 s on 868.95 MHz, the XIAO sends a 12-byte frame with `then_rx` 20 times and reports when its detector fires | `tx_done` end to `rx_start(preamble)` 857 to 951 µs over 17 of 20 rounds (median 880 µs), which includes the 16-bit detector at 38 400 bit/s (417 µs); so the receiver is listening within about 540 µs of the end of the frame. The other 3 rounds fell outside the V3's preamble |
| 2026-12-04 | Real devices through the 868 MHz radio: a Home IO Control hub on an ESP32-C3 (main, protocol 0.10, `bridle_band: io_868`) over the UART to the XIAO with the Wio-SX1262, firmware `0.9.0-dev.3+gda0d5c2` (sources of 0.10.0), a Somfy Izymo dimmer and a Somfy Sunea io awning the hub is paired with | the dimmer: 20 of 20 status reads answered on the first try (45 to 47 ms after the start of the try, the host's channel check and the transmission included), the same 20 reads from the Heltec V3 also 20 of 20; 15 light commands (on, off, 50 % five times each), each challenged and answered on the first try and followed by a status read of the commanded level. The awning: a status read at rest (0 %), open (8 % after 6 s), stop (stopped at 17 %), close (0 %), each authenticated; all on the first try but the stop, answered on try 2. One hub on the air at a time |
| 2026-12-04 | Preamble length on air, an RTL-SDR receiver (SNR about 35 dB) on the same host's frames | 19 of 19 frames decoded with a valid CRC. The 48-byte preamble measured 10.104 ms (programmed 10.000 ms), the 2448-byte wake-up preamble 510.104 ms (programmed 510.000 ms): 4 bits more than programmed on every frame, as on the V3. The decoder is exact at 38 dB and within 2 bits from 23 dB down to about 8 dB |
| 2026-12-04 | The host's send overhead: the time from its `tx` command to the `tx_done`, beyond the host's estimate of the frame's air time and the command's UART transfer, the ESP32-C3 host over USB logging | 868 MHz, 207 tries: median 2.73 ms, 95th percentile 3.17 ms, maximum 4.36 ms (19 tries before and 188 after the first API command, no difference); 2.4 GHz, 87 tries: median 1.64 ms, maximum 2.27 ms. Every try stayed within 5 ms of the estimate |
| 2026-12-04 | The 868 MHz radio behind the C3 with two phantom devices, protocol 0.10 | boot and the four exchanges of the host (a name and a status request to each phantom node, each after the host's own channel readings), recorded as the corpus session `bridle_868_hardware_phantom_exchanges`: 246 messages, the session linter clean |

The 2.4 GHz runs depend on the distance between the boards: Q8 assumes a path loss, and with the boards
farther apart than a few centimetres it passes only at `--path-loss-db 55`, which is the state recorded above.
At that distance Q7 lost one frame in one of four runs on the build in the table and in three of four on the
build before it, a single frame each time. The independent confirmation of the preamble length with a software-defined radio has not been
run.

## Fuzzing

`make fuzz-codec` puts arbitrary bytes through the deframer and every accepted body through its
codec, and requires that whatever decodes encodes back to the same bytes.

`make fuzz-dispatcher` ([`tests/fuzz/fuzz_dispatcher.cpp`](../tests/fuzz/fuzz_dispatcher.cpp)) runs
the whole core on the simulator. Its input is a script of records: bytes for a link, a command the
harness frames with a valid CRC, a stretch of simulated time, a frame on the air (802.15.4, or
`gfsk_raw` with a preamble, an optional sync word and a payload), a link held or released, a reset.
Commands may name either radio of the dual-band device. It checks, on everything the device writes:

- nothing crashes, reads out of bounds or fails an `assert` of the core;
- every message decodes with the codec, as one the co-processor may send;
- the message counter of each link is continuous and restarts at 0 with a boot `ready`;
- once the host reads again and time has run on, every command that needs a reply got exactly one
  (`set_params`: at least one), unless the device booted or entered its bootloader after it.

Both targets seed from the spec's vectors (the dispatcher target also from four scripts that set up the
`gfsk_raw` radio and listen, scan, send or meet a preamble with no sync word) and run for `FUZZ_TIME` seconds (default 60); CI runs
them weekly for ten minutes each. A crash leaves a `crash-…` file; run the binary on it to
reproduce, with `KITE_FUZZ_TRACE=1` to print every message the device wrote:

```bash
KITE_FUZZ_TRACE=1 ./build/fuzz/fuzz_dispatcher crash-0123abcd
```

## Coverage

`make coverage` runs the unit and simulator tests and the conformance run, all instrumented, and
reports the line coverage of `src/core/` (`build/coverage/coverage.txt` lists the lines that no
test ran) and of `src/models/`, `src/ports/sx1262/` and `sim/`. Each fails below `COVERAGE_MIN`, 90 percent by default; the target is not part of `make check`.
Line coverage of `src/core/` stands at 93.3 percent; a second report covers `src/models/`, the SX1262 port and `sim/` and stands at
97.4 percent (`build/coverage/coverage_models_ports_sim.txt`). `src/ports/nrf52840/` and `main.cpp` need the chip and run only on a board,
under the bench checks above. What is left in `src/core/` is code that cannot run, and a template that the tool counts once per
instantiation:

| Where | Why no test reaches it |
|---|---|
| `src/core/codec/messages.h`, `visit_body` | One template, counted per instantiation: the dispatcher's instantiation never sees the reply types, which every other instantiation runs (`codec_vectors_test` passes every vector through the table) |
| `src/core/dispatcher.h` (generic `run_`), `dispatcher.cpp` (the visiting lambda) | The no-op overload for reply body types exists so the table compiles; `bridle::is_known_command` keeps a reply type from ever reaching it |
| `src/core/dispatcher.cpp`, two `default:` labels | The switches list every host command that can arrive there |
| `src/core/event_queue.h`, the failed encode in `event()` | The fields of every event fit `MAX_EVENT_BODY`; the failure path exists so a producer never ignores an error |
| `src/core/logger.cpp`, `vsnprintf` returning a negative number | Every format string is a constant of the core |
| `src/core/radio.cpp`, `on_end_timeout_` with no frame arriving; `src/core/scan.cpp`, `on_timer_` with no scan running | Every path that ends the frame or the scan cancels the timer first; the guard covers a timer that already fired |
