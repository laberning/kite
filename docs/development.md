# Development

## Prerequisites

Ubuntu 24.04 (the CI runner) or similar:

```bash
sudo apt-get install -y g++ clang clang-format clang-tidy yamllint libgtest-dev python3-venv
```

PlatformIO needs no separate install: `scripts/pio.sh` puts the pinned version into a venv under
`build/tools/` on first use, and PlatformIO downloads the pinned nRF52 platform into
`~/.platformio`. No Java is needed: the Bridle specification is checked in its own repository; Kite takes its release files
(see [The Bridle release](#the-bridle-release)).

## Everyday targets

```bash
make check            # lint + unit-test + unit-test-asan + build-all + conformance-sim + session-replay; run before every pull request
make unit-test        # host tests (GoogleTest), including every spec vector through the codec
make unit-test-asan   # the same under ASan/UBSan, in its own object tree
make lint             # format-check yamllint clang-tidy include-graph script-test bridle-check docs-link-check docs-prose-check doxygen-check
make format           # clang-format the C++ sources
make sim              # build/sim/kite-sim, the simulated co-processor
make conformance-sim  # the spec's conformance runner against it, and the linter on the trace it leaves
make session-replay   # the host sessions recorded in tests/corpus/sessions, replayed into the simulator
make script-test      # the self-tests of the scripts in scripts/
make doxygen-check    # every file, type, member and function carries its Doxygen comment (no Doxygen needed)
make build BOARD=itsybitsy_nrf52840    # one firmware; BOARD is an environment of platformio.ini
make build-all        # every board (itsybitsy_nrf52840, xiao_nrf52840, xiao_nrf52840_sx1262, feather_nrf52840)
make build KITE_DEV=1 # a development firmware: all log levels (KITE_LOG_LEVEL 4) and the development-only params
make build KITE_RSSI_SETTLE_US=N  # a build with another clear-channel settle on the SX1262 (for measuring it; see docs/testing.md)
make build KITE_NRF_RSSI_SETTLE_US=N  # a build with another RSSI settle on the nRF52840 802.15.4 radio (for measuring it; see docs/testing.md)
make build KITE_NRF_RSSI_SPIN=1 KITE_RSSI_PROBE=1  # a measuring build whose `get_rssi` samples at the settle exactly (a sweep of the settle; development only, docs/testing.md)
make build KITE_RSSI_PROBE=1  # a build that logs how long each `get_rssi` reply took on its own clock (docs/testing.md, scripts/rssi_reply.py)
make unit-test-probe  # the host tests with that measurement compiled in
make unit-test-dev    # the host tests with the development measurements (KITE_DEV) compiled in
make upload BOARD=…   # flash over USB (serial DFU; needs the board's serial port)
make uf2 BOARD=…      # build, then print the path of firmware.uf2 (UF2_DRIVE=/mnt/e also copies it)
make release-files   # (refuses KITE_DEV, KITE_RSSI_PROBE and KITE_NRF_RSSI_SPIN builds) build-all, then build/release/: kite-<version>-<board>.uf2 per board, SHA256SUMS, release notes
make logs BOARD=…     # serial monitor
make fuzz-codec       # libFuzzer on the codec, FUZZ_TIME seconds (default 60), seeded from the vectors
make fuzz-dispatcher  # libFuzzer on the whole core on the simulator (docs/testing.md)
make coverage         # line coverage of src/core, and of the models, the SX1262 port and sim/, from the tests and the conformance run; each fails below 90 %
```

## Flashing from Windows with WSL2

WSL2 cannot see Windows USB devices on its own, so `make upload` and `make logs` find no serial
port (PlatformIO falls back to the dummy `/dev/ttyS0` and fails with "Input/output error"). Share
the board with WSL2 through [usbipd-win](https://github.com/dorssel/usbipd-win).

Once, in an administrator PowerShell on Windows:

```powershell
winget install dorssel.usbipd-win
```

Then for each board, in PowerShell:

```powershell
usbipd list                                        # note the BUSID of the "ItsyBitsy nRF52840 Express" or XIAO
usbipd bind --busid <BUSID>                        # once per board, needs administrator rights
usbipd attach --wsl --auto-attach --busid <BUSID>  # keeps the board attached across resets; leave it running
```

`--auto-attach` matters because `make upload` resets the board into the bootloader, which
re-enumerates the USB device; a plain `usbipd attach --wsl --busid <BUSID>` drops at that point.

usbipd shares a device per USB identity, and the bootloader is another identity than the application (on
the ItsyBitsy `239a:0051` or `239a:0052` against `239a:8051`, on the XIAO `2886:0045` against `2886:8045`).
Bind each identity once: with the board in its bootloader (after a failed upload, or a double-tap of
reset), `usbipd list` shows it as "Not shared"; run `usbipd bind --busid <BUSID>` again then. Until the
bootloader is shared, Windows keeps it (Explorer opens its UF2 drive) and an upload waits for a port that
never reaches WSL2.
With the board attached, `/dev/ttyACM0` exists in WSL2 and `make upload BOARD=<env>` (it waits for the bootloader's own port after the reset, which usbipd
attaches only after 5 to 10 s, resets the board again when the bootloader gave up first, and repeats a failed
attempt) and `make logs BOARD=<env>` work as on Linux; with two boards attached, name the
port: `PLATFORMIO_UPLOAD_PORT=/dev/serial/by-id/… make upload BOARD=<env>`. Two Linux-side requirements remain: PlatformIO's udev
rules (`99-platformio-udev.rules`, see the
[PlatformIO udev guide](https://docs.platformio.org/en/latest/core/installation/udev-rules.html))
and membership of the `dialout` group.

A UF2 file needs none of this: `make uf2 BOARD=<env>` prints the path of `firmware.uf2`; double-tap
reset and drag the file onto the drive that appears in Windows Explorer.

## Firmware on the bench

A change to a port's radio code is not done until Q8 and Q10 have run on hardware; the simulator and the host
tests never execute port code ([Testing](testing.md#what-checks-what)).

The boards run the same firmware; only `src/boards/<board>.h` differs. The fourth environment,
`xiao_nrf52840_sx1262`, adds the SX1262 as radio 1 (below); the plain `xiao_nrf52840` stays single-radio.

| Board | UART RX (from the ESP32) | UART TX (to the ESP32) | LED |
|---|---|---|---|
| ItsyBitsy nRF52840 Express | pin `0` / RX, P0.25 | pin `1` / TX, P0.24 | P0.06 |
| XIAO nRF52840 | pad D7, P1.12 | pad D6, P1.11 | P0.26 (red, lit by a low level) |
| Feather nRF52840 Express | pin RX, P0.24 | pin TX, P0.25 | P1.15 |

**XIAO with the Wio-SX1262** (`make build BOARD=xiao_nrf52840_sx1262`). The pin-header Wio-SX1262 stacks on
the XIAO's pads; the UART wires stay as above. Its pins ([`xiao_nrf52840_sx1262.h`](../src/boards/xiao_nrf52840_sx1262.h)):

| Signal | Pad | nRF pin |
|---|---|---|
| NSS | D4 | P0.04 |
| DIO1 | D1 | P0.03 |
| BUSY | D3 | P0.29 |
| RESET | D2 | P0.28 |
| RXEN (RF switch) | D5 | P0.05 |
| SCK / MISO / MOSI | D8 / D9 / D10 | P1.13 / P1.14 / P1.15 |

The 30-pin board-to-board variant of the module uses other pads and is not supported. The module's TCXO is
1.8 V and its antenna must be fitted before the radio transmits. How the port uses the pins is in
[ADR 0009](adr/0009-the-sx1262-runs-from-the-main-loop-behind-a-bus-interface.md).

The UART is 1 000 000 baud, 8N1, no flow control (spec §2.1): cross the lines (the board's TX to
the other side's RX), join the grounds, and use 3.3 V logic. 1 Mbaud is verified with an ESP32-C3
running Home IO Control as host (11 of 11 resets, no link errors, see [testing.md](testing.md)).
A 3.3 V USB-UART adapter set to 1 Mbaud can stand in for the ESP32. If Kite's boot `ready` arrives on
the adapter and no command is answered, first check that no USB tool has talked to the board since its
last reset, or until its port closes or its host falls silent: the board takes the first link that sends a valid
command as its host link and answers the other with `error(link_in_use)` (see below). A run that blamed 1 Mbaud and the adapter's rate table (a CP2102)
started with USB probes on the board, so it proves nothing about the adapter; it has not been repeated with a
freshly reset board.

Any build can run the UART at another rate, for a host or an adapter that cannot send a clean
1 Mbaud: `make upload BOARD=… KITE_UART_BAUD=921600` (115200, 230400, 460800, 921600 or 1000000; add
`KITE_DEV=1` for a development build; a host that receives at 2.4 GHz needs 460800 or more, because the 802.15.4
events of another controller's wake train do not fit a slower link). The host must run the same rate, or the link stays silent:
the runner's `--baud` names it, and Home IO Control's `uart: baud_rate:` does on the ESP32 side. The
rate is a build-time choice rather than a Bridle param so that a host can never cut itself off from
the board ([ADR 0008](adr/0008-the-uart-baud-rate-is-a-build-option.md)).

If the host's `hello` over the UART gets only `error` replies with code `link_in_use` (0x0C), the
board has taken the USB link as its host link: something talked to it over USB since its last reset
(`bench.py`, the runner, a serial monitor that sends commands). Reset the board; it is the same cause
whatever the baud rate, so check it before suspecting the rate or the wiring. The claim is freed without a
reset in two ways: closing the USB port that holds it releases it at once, and a host link that sends no command for
60 s can be taken over by a `hello` on the other link (spec §2.1). A hub on the UART therefore gets the board back
after the PC tool exits, with no reset line: its `hello` is accepted as soon as the port is closed, or after the
60 s the hub keeps retrying for. A takeover leaves the radios unconfigured, so the hub configures them again; its
`ready` reports `reset_cause` `link_takeover`.

The USB CDC-ACM port needs no wiring; the first link on which a valid command arrives is the host
link until the next reset, until its port closes, or until another link's `hello` takes it after 60 s of silence
(spec §2.1). A tool that holds the port open for a long time sends a command at least every 30 s (the bench scripts
do, through `bridle.benchkit.keep_alive`); a silent one is taken over by whoever says `hello` next.

The LED blinks until a host has sent a valid command, then stays on.

A development build (`make build KITE_DEV=1`) measures the longest critical section (ADR 0005's
budget is 100 µs) and reports it every 5 s, when it grew, as a `log` event at level `warn`
(`scripts/bench.py listen --log` shows it) with the code addresses where that section began and ended
(`arm-none-eabi-addr2line -e .pio/build/<board>/firmware.elf <address>`). `KITE_LOG_LEVEL=2` builds it at the
release log level, which is the build the budget applies to: the `info` and `debug` lines of a level 4 build
are formatted inside the sections. It also logs, per frame, how late the port told the core of a received
`gfsk_raw` frame (`rx end … us after sync, told … us later`) and, per transmission, how long after the command the
first preamble bit was on air (`tx on air … us after the command`).

`ready`'s `fw_version` comes from `git describe` through `scripts/pio_version.py`: `0.1.0` on the
commit tagged `v0.1.0`, `0.0.0-dev+g<sha>` before the first tag, with `.dirty` appended for
uncommitted changes.

The radio needs the 32 MHz crystal oscillator; the firmware starts it at boot and restarts it from
the main loop if TinyUSB stops it when USB is unplugged or suspended.

The firmware runs no hardware watchdog: it would keep running into the bootloader and break
`make upload` and `enter_bootloader` ([ADR 0006](adr/0006-no-hardware-watchdog.md)).

### USB behaviour the tools know about

- **A reset re-enumerates the board.** `soft_reset` (and `make upload`) resets the whole chip, USB
  device included: the port disappears for about 1 s natively and 5 s or more through usbipd, and
  may come back under another `/dev/ttyACMn`. Use the `/dev/serial/by-id/` path, which does not
  change. `bridle-conformance` and `scripts/bench.py` reopen a port that went away, and
  `--boot-timeout-s 20` gives the boot `ready` the time re-enumeration takes (so C1's 2 s only means
  something over the UART).
- **Nothing is written before the host is ready.** The USB link accepts bytes only after the host
  has had the port open (DTR high) for 300 ms, because a host's `open()` is not finished when DTR
  rises: pyserial, for one, discards its input buffer as the last step of opening. Whenever a host
  opens the port before it has sent a command, the board stages its boot `ready` again, with event
  counter 0, so a host that opens the port late, or loses the first one, finds it ([ADR 0004](adr/0004-kite-answers-bridle-on-uart-and-usb-cdc.md)).
  A host therefore sees no byte for 300 ms after it opens the port, and the replies to commands it
  sends in that time (a `hello`, a `soft_reset`) arrive after the 300 ms, in order. A tool that
  waits for a reply waits at least that long after opening.
- **A reboot waits until the host has taken the replies.** `soft_reset` and `enter_bootloader` send
  their `ack` first, as the Bridle spec requires. The board then reboots once every queued reply has
  been written, the USB FIFO is empty and the bulk IN transfer that carried them has completed (the
  host has polled it), so a reply is never lost in a transfer the reset interrupts. A link that
  does not take the bytes (a host that does not read, a closed port) cannot hold the reboot back: the
  board reboots after the longest time any of its links withholds bytes (300 ms on USB, none on the
  UART) plus 200 ms (`reboot_drain_bound_ms()` in `src/core/dispatcher.h`), counted from the command,
  so a board with a USB port waits up to 500 ms, also for a host on the UART ([ADR 0011](adr/0011-a-reboot-waits-for-the-last-byte-to-leave-the-link.md)).
  On the UART the last reply has left when the last stop bit has: the UART link waits one character time
  (10 bits at the build's baud rate, 87 µs at 115200 and 10 µs at 1 Mbaud) after the DMA's `ENDTX` event, which
  the chip documents only as "last TX byte transmitted". The wait counts only in this decision and never delays
  a transfer. This is by design and has not been measured on hardware.
- **The `ack` of a reset is not a confirmation.** The board has sent it and the host's USB stack has
  acknowledged it, but the host's operating system may discard bytes it has not delivered to the
  program when the port drops (Linux drops unread tty input at hangup), and the loss is more likely
  when the host stack delays its writes. After `soft_reset` or `enter_bootloader` a host keeps reading,
  does not wait for the `ack` to arrive, and takes the boot `ready` with `reset_cause` `soft` on the
  reopened port as the confirmation. It sends nothing between the reset and that `ready`: a command
  sent then may be lost with the old port.
- **After a re-attach the first open of the port is sometimes deaf**, in one direction or both (seen
  under usbipd-win; Nordic forum threads describe the same kind of host/device desynchronisation
  after a device reset, with "close the port, reset, reopen" as the cure). The tools
  open the port a second time after it comes back.

## Releases

Pushing a tag `vX.Y.Z` releases Kite: the release workflow runs `make check`, then `make release-files
RELEASE_TAG=vX.Y.Z`, and publishes a GitHub release with one `kite-X.Y.Z-<board>.uf2` per board, `SHA256SUMS` and
notes that say which file is for which board. The firmware's version comes from `git describe`, so tag the commit
the release is built from; `RELEASE_TAG` refuses a build that reports any other version (a dirty tree, or a commit
after the tag), and the workflow then publishes nothing.

```bash
git tag v0.6.0 && git push origin v0.6.0
```

## The Bridle release

`src/bridle/bridle_protocol.h` and `tests/bridle/` (the vectors and scenarios headers) are the generated headers of one
[Bridle](https://github.com/laberning/bridle) release, and `BRIDLE_VERSION` names its tag, the protocol version, its commit and the hash
of every file. Take a newer release with

```bash
scripts/bridle-update.sh bridle-v0.9.0      # or: --dist DIR for the `dist/` of a local `make release`
```

It checks every file against the release's `SHA256SUMS`, writes the headers and `BRIDLE_VERSION`, and pins the
release's Python wheel in `scripts/requirements-dev.txt`; commit the result on its own.

- `make bridle-check` fails when a header differs from the hash `BRIDLE_VERSION` names, the wheel pin does not
  match it, or its `protocol=` differs from the header's `PROTO_MAJOR.PROTO_MINOR`. The headers are generated, so `make format` and clang-tidy leave them alone.
- `scripts/bridle-update.sh --verify bridle-v0.9.0` downloads a release and compares it with what is pinned.
- `make tools` installs the pinned wheel into `build/tools/venv/`: the conformance runner, the session tools and the
  bench scripts import it. `BRIDLE_WHEEL=<wheel>` installs a local build or a download of the same file instead (the hash must match); without it, a sibling `../bridle/dist/` wheel with the pinned hash is used.
  While the Bridle repository is private the pinned URL needs credentials: download the wheel with
  `gh release download <tag> --repo laberning/bridle` and pass it as `BRIDLE_WHEEL`; CI does the same with the
  secret `BRIDLE_READ_TOKEN`, and `scripts/bridle-update.sh` uses `gh` when it is logged in.
- A nightly job warns when Bridle has published a newer protocol version than `BRIDLE_VERSION` names; a newer patch
  release of the same protocol is a notice only.

## The simulator

`kite-sim` is the core running on the simulated world of `sim/`: a clock that moves only when it
is told to, a platform, two host links, the 802.15.4 radio of the nRF52840 model as radio 0 and the
`gfsk_raw` radio of the SX1262 model as radio 1 (the dual-band board), and the air
between it and its peers. It is the code that ships in the firmware, and nothing else: the checks
that qualify the simulator are the ones that will qualify a board.

The simulator has no interface of its own. A program drives it over the control channel of the spec
([§11.1](https://github.com/laberning/bridle/blob/bridle-v0.9.0/README.md#111-simulator-control-channel)), a few lines of text on file descriptors the driver opens; the driver
of this repository is the spec's conformance runner. Run the simulator by hand only to look at its
output:

```bash
build/tools/venv/bin/bridle-conformance --sim build/sim/kite-sim --trace build/sim/session.trace
```

`--trace FILE` records every message of the first link in the trace format of spec §12.1. It is
built with development log levels (`KITE_LOG_LEVEL` 4), so check C8 has logs to drop; the unit
tests and the firmware keep the release level.

`make conformance-sim` runs the runner with `--expect tests/conformance_sim_expected.txt`, which
lists every check and scenario with the status it must have. A check that turns into a skip, or a
scenario that goes missing, fails the run like a check that fails. When a new spec adds a check,
the run fails until the file names it; add the line with the status the run prints. Then
`bridle-session check` reads the trace the run left and applies every rule a trace can show (event
counter, replies, ordering, times, strobe accounting).
