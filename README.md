# Kite
[![CI](https://github.com/laberning/kite/actions/workflows/ci.yml/badge.svg)](https://github.com/laberning/kite/actions/workflows/ci.yml)
[![Fuzz](https://github.com/laberning/kite/actions/workflows/fuzz.yml/badge.svg)](https://github.com/laberning/kite/actions/workflows/fuzz.yml)
[![Full stack](https://github.com/laberning/kite/actions/workflows/fullstack.yml/badge.svg)](https://github.com/laberning/kite/actions/workflows/fullstack.yml)
[![Licence: MIT](https://img.shields.io/badge/licence-MIT-blue.svg)](https://github.com/laberning/kite/blob/main/LICENSE)
![Chip: nRF52840](https://img.shields.io/badge/chip-nRF52840-informational)

Kite is the firmware for the second small board that does the 2.4 GHz radio work next to the ESP32 running
[Home IO Control](https://github.com/laberning/home_io_control). You need it only to control 2.4 GHz
io-homecontrol devices, the variant VELUX sells outside Europe. No ESP32 radio is known to receive that variant, so
a board with an nRF52840 chip listens and sends for it, and the ESP32 does everything else. Flash the firmware once
from a release, wire the board to the ESP32, and the rest happens in Home IO Control.

## What you need

- An ESP32 board running Home IO Control, set up as the
  [Home IO Control page for 2.4 GHz](https://github.com/laberning/home_io_control/blob/main/docs/2-4-ghz.md)
  describes. That page also explains what the variant is and which devices use it, and its
  [hardware page](https://github.com/laberning/home_io_control/blob/main/docs/hardware-2-4-ghz.md) lists pairs of
  boards that fit together.
- One of these boards, with a USB cable:

| Board | Release image | Tested how |
|---|---|---|
| Adafruit ItsyBitsy nRF52840 Express | `itsybitsy_nrf52840` | The 2.4 GHz conformance checks run on hardware |
| Seeed XIAO nRF52840 | `xiao_nrf52840` | The 2.4 GHz conformance checks run on hardware; runs behind an ESP32-C3 with Home IO Control |
| Adafruit Feather nRF52840 Express | `feather_nrf52840` | Runs real blinds in a user's installation with Home IO Control; the conformance checks have not been run on it |
| Seeed XIAO nRF52840 with the Wio-SX1262 | `xiao_nrf52840_sx1262` | 2.4 GHz as the XIAO. The extra 868 MHz radio is for testing and development only, not for use |

Each release has two files per board: `kite-<version>-<image>.uf2`, which installs the update loader and Kite together, and `kite-<version>-<image>.image`, Kite alone for updating a board over its UART wires. [Boards](docs/boards.md) has the pins of each board.

## Get it running

1. Download the `.uf2` file for your board from the [Releases](https://github.com/laberning/kite/releases) page.
2. Put it on the board: double-tap reset and drag the file onto the drive that appears.
   [Flashing](docs/flashing.md) has the details, the check that it runs and how to update.
3. Wire the board to the ESP32 as the
   [hardware page of Home IO Control](https://github.com/laberning/home_io_control/blob/main/docs/hardware-2-4-ghz.md) shows
   for your pair of boards, then configure Home IO Control as
   [its 2.4 GHz page](https://github.com/laberning/home_io_control/blob/main/docs/2-4-ghz.md) describes. The pins
   of each board are in [Boards](docs/boards.md).

## Status

Kite implements every command and event of Bridle protocol 0.11 for both radios and passes the specification's
conformance checks on a simulator. Every board build puts the protocol's update loader in front of Kite
([ADR 0017](docs/adr/0017-the-loader-and-the-application-share-a-fixed-flash-layout.md),
[ADR 0018](docs/adr/0018-the-loader-serves-the-update-messages-and-never-hangs.md)); its rules pass the conformance
checks on the simulator. The 2.4 GHz checks were run on hardware; the 868 MHz radio's transmit bytes and
timing, receive, clear-channel check and false preambles were measured under protocol 0.4 and have not been repeated.
On 2026-12-04 a Somfy Izymo dimmer and a Somfy Sunea io awning answered through that 868 MHz radio, behind a Home IO
Control hub, on firmware `0.9.0-dev.3+gda0d5c2` (the sources of 0.10.0); [ADR 0016](docs/adr/0016-real-devices-answer-through-the-868-mhz-radio.md) says what was shown.
[Testing](docs/testing.md) says what was run and what each result was, and the
[conformance list](https://github.com/laberning/bridle/blob/main/release/CONFORMANCE.md) of the Bridle release has
the level of every check per board. What runs with real devices is reported on the
[Home IO Control page for 2.4 GHz](https://github.com/laberning/home_io_control/blob/main/docs/2-4-ghz.md).

## Where to go next

| I want to | Go to |
|---|---|
| Put the firmware on a board or update it | [Flashing](docs/flashing.md) |
| Wire a board to the ESP32 | [Boards](docs/boards.md) |
| Build the firmware, run the bench tools, or port it to another chip | [Development](docs/development.md) |
| Understand how the code is organised | [Architecture](docs/architecture.md) |
| See what is tested and how | [Testing](docs/testing.md) |
| Know why it is built this way | [Architecture Decision Records](docs/adr/README.md) |
| Read the protocol the firmware implements | [Bridle](https://github.com/laberning/bridle) |

## Part of

The three parts of the project that adds 2.4 GHz io-homecontrol to Home Assistant:

- [Home IO Control](https://github.com/laberning/home_io_control): the ESPHome component and the user documentation. Start here.
- [Kite](https://github.com/laberning/kite): firmware for the radio co-processor, the reference implementation of Bridle.
- [Bridle](https://github.com/laberning/bridle): the protocol between the ESP32 and the co-processor.

## Getting help

If you use the devices and something does not work, open an issue in
[Home IO Control](https://github.com/laberning/home_io_control/issues), whichever part causes it. Open an issue here
only if you build or port the firmware.

## Acknowledgments

[maser228](https://github.com/maser228) runs Kite on a Feather stack with real VELUX blinds. Those field tests are
the firmware's validation with real devices.

## License

MIT, see [LICENSE](LICENSE).
