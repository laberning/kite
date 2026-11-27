# Kite
[![CI](https://github.com/laberning/kite/actions/workflows/ci.yml/badge.svg)](https://github.com/laberning/kite/actions/workflows/ci.yml)
[![Fuzz](https://github.com/laberning/kite/actions/workflows/fuzz.yml/badge.svg)](https://github.com/laberning/kite/actions/workflows/fuzz.yml)
[![Full stack](https://github.com/laberning/kite/actions/workflows/fullstack.yml/badge.svg)](https://github.com/laberning/kite/actions/workflows/fullstack.yml)
[![Licence: MIT](https://img.shields.io/badge/licence-MIT-blue.svg)](https://github.com/laberning/kite/blob/main/LICENSE)
![Chip: nRF52840](https://img.shields.io/badge/chip-nRF52840-informational)

Kite is radio co-processor firmware for [Home IO Control](https://github.com/laberning/home_io_control).
It gives an ESP32 running Home IO Control radios it cannot drive itself:

- the 2.4 GHz io-homecontrol variant (IEEE 802.15.4 O-QPSK with a custom start-of-frame delimiter), on
  the nRF52840's own radio;
- the 868 MHz io-homecontrol band (38.4 kb/s GFSK with long wake-up preambles, as `gfsk_raw`), on an
  SX1262 behind the nRF52840.

The ESP32 and the co-processor talk the Bridle protocol over a UART, or a PC talks it over USB. The host
decides what to send and when; the firmware turns that into precisely timed radio operations and reports
what it hears with the time it heard it.

**Status.** The firmware implements every Bridle command and event of protocol 0.9 for both radios and passes
the spec's conformance checks on a simulator. The 2.4 GHz conformance checks have been repeated on boards
under 0.5; the 868 MHz radio's transmit bytes and timing, receive, clear-channel check and false preambles
were measured under protocol 0.4 and have not been repeated. [Testing](docs/testing.md) says what was run and
what each result was. Kite has not been validated against a real receiver or a real remote.

## What is here

| Part | Where | What it is |
|---|---|---|
| Bridle release | [`src/bridle/`](src/bridle/), [`tests/bridle/`](tests/bridle/), [`BRIDLE_VERSION`](BRIDLE_VERSION) | The generated headers of the Bridle release the firmware implements ([specification](https://github.com/laberning/bridle/blob/bridle-v0.9.0/README.md)); `BRIDLE_VERSION` names the tag, the commit and the hashes |
| Codec | [`src/core/codec/`](src/core/codec/) | COBS, CRC-16/KERMIT, framing, every message body; passes every spec vector, both ways |
| Core | [`src/core/`](src/core/) | Command dispatcher, event queue, host links, timers, strobe, idle scan and one state machine per radio; portable C++17 |
| Chip models and ports | [`src/models/`](src/models/), [`src/ports/`](src/ports/) | What each chip advertises and how long it takes, and the nRF52840 and SX1262 implementations of the hardware interfaces |
| Simulator | [`sim/`](sim/) | The same core on simulated time and air: `kite-sim`, driven by the spec's conformance runner |
| Boards | [`platformio.ini`](platformio.ini), [`src/boards/`](src/boards/) | Adafruit ItsyBitsy nRF52840 Express, Seeed XIAO nRF52840, Seeed XIAO nRF52840 with the Wio-SX1262 (the dual-band board), Adafruit Feather nRF52840 Express |
| Bench tools | [`scripts/`](scripts/) | `bench.py` and `bench868.py` talk to a board over USB; `session_replay.py` replays recorded host sessions into the simulator |

How the code is organised and which rules keep it portable: [Architecture](docs/architecture.md).
How to build, flash and wire it: [Development](docs/development.md). How it is tested:
[Testing](docs/testing.md). Why it is built this way: [Architecture decisions](docs/adr/README.md).

## License

MIT, see [LICENSE](LICENSE).
