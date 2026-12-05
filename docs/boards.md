# Boards

Where to connect each supported board to the ESP32. This page is the one place for the co-processor's pins; the
ESP32's side is in the
[Home IO Control hardware page for 2.4 GHz](https://github.com/laberning/home_io_control/blob/main/docs/hardware-2-4-ghz.md).
To put the firmware on a board first, see [Flashing](flashing.md).

## The wires

Two UART signals join the two boards, and the grounds; a reset wire is optional:

| Wire | Direction | Notes |
|---|---|---|
| UART, ESP32 TX to the board's RX | ESP32 to board | 3.3 V logic |
| UART, board's TX to ESP32 RX | board to ESP32 | the lines cross: a TX goes to an RX |
| Reset (optional) | ESP32 to board | lets the host restart the board; active low, one 10 ms pulse ([spec §2.1](https://github.com/laberning/bridle/blob/bridle-v0.11.0/SPECIFICATION.md#21-transport-bindings)); join it to the reset pin or pad your board's maker marks as reset |
| Ground | | join the grounds of the two boards |

The UART runs at 1 000 000 baud, 8N1, no flow control. The ESP32 must be set to the same rate: a board built for
another rate (a [build option](development.md#firmware-on-the-bench), for a host or an adapter that cannot send a
clean 1 Mbaud) stays silent otherwise; the lowest rate a host that receives at 2.4 GHz can use is in
[spec §2.1](https://github.com/laberning/bridle/blob/bridle-v0.11.0/SPECIFICATION.md#21-transport-bindings). 1 Mbaud is
verified with an ESP32-C3 running Home IO Control as host (11 of 11 resets, no link errors,
[Testing](testing.md#bench-record)).

The board is also a USB device. USB needs no wiring, but a program on a PC that talks to the board over USB takes
the board's host link, and the board then refuses the ESP32 on the UART with `link_in_use`. Close the program, or
reset the board; [Development](development.md#firmware-on-the-bench) has the details.

## Pins of each board

| Board | Release image | UART RX (from the ESP32's TX) | UART TX (to the ESP32's RX) | LED |
|---|---|---|---|---|
| Adafruit ItsyBitsy nRF52840 Express | `itsybitsy_nrf52840` | pin `0` / RX, P0.25 | pin `1` / TX, P0.24 | P0.06 |
| Seeed XIAO nRF52840 | `xiao_nrf52840` | pad D7, P1.12 | pad D6, P1.11 | P0.26 (red, lit by a low level) |
| Seeed XIAO nRF52840 with the Wio-SX1262 | `xiao_nrf52840_sx1262` | pad D7, P1.12 | pad D6, P1.11 | P0.26 (red, lit by a low level) |
| Adafruit Feather nRF52840 Express | `feather_nrf52840` | pin RX, P0.24 | pin TX, P0.25 | P1.15 |

The names in the second column are the environments of [`platformio.ini`](../platformio.ini) and the middle part of
the release file names (`kite-<version>-<image>.uf2`). The pins are in the board headers of
[`src/boards/`](../src/boards/).

What the LED shows is in [Flashing](flashing.md#check-that-it-runs).

## Where the firmware sits in flash

Every board runs the update loader in front of Kite. The flash is the same on both bootloader variants, one page
further up on the XIAO because its SoftDevice is one page larger
([ADR 0017](adr/0017-the-loader-and-the-application-share-a-fixed-flash-layout.md)):

| Area | ItsyBitsy and Feather (S140 6.1.1) | Both XIAO boards (S140 7.3.0) | Size |
|---|---|---|---|
| Loader | `0x26000` | `0x27000` | 32 KB reserved; the build measures about 6 KB |
| State page, the record of the valid application | `0x2E000` | `0x2F000` | 4 KB |
| Kite | `0x2F000` | `0x30000` | up to `0xED000`, the end of the Arduino core's application area |

The numbers are written once, in [`loader/layout.h`](../loader/layout.h). `make loader-uf2 BOARD=<image>` writes the
UF2 that installs all three areas (the loader, the state record, Kite) in one drag onto the bootloader drive, and a
release's `.uf2` is that file; the `.uf2` of an application environment alone holds Kite only and does not start: the
loader starts an application only when the state record vouches for its hash. The release's `.image` file is Kite alone
behind Bridle's image header, with the `board` name of the board (`itsybitsy-nrf52840`,
`xiao-nrf52840`, `xiao-nrf52840-sx1262`, `feather-nrf52840`): the loader refuses an image that names another board.

An update over the wires assumes a bootloader that does not check a CRC of the installed image. The Adafruit bootloader can
check one at every start, but its update paths store none, so the check is off on these boards
([ADR 0019](adr/0019-the-release-carries-the-loader-and-an-update-assumes-no-crc-check.md)).

## XIAO with the Wio-SX1262

The pin-header Wio-SX1262 stacks on the XIAO's pads and adds an 868 MHz radio as radio 1; the UART wires stay as
above. Its pins ([`xiao_nrf52840_sx1262.h`](../src/boards/xiao_nrf52840_sx1262.h)):

| Signal | Pad | nRF pin |
|---|---|---|
| NSS | D4 | P0.04 |
| DIO1 | D1 | P0.03 |
| BUSY | D3 | P0.29 |
| RESET | D2 | P0.28 |
| RXEN (RF switch) | D5 | P0.05 |
| SCK / MISO / MOSI | D8 / D9 / D10 | P1.13 / P1.14 / P1.15 |

The 30-pin board-to-board variant of the module uses other pads and is not supported. The module's TCXO is 1.8 V and
its antenna must be fitted before the radio transmits. How the port uses the pins is in
[ADR 0009](adr/0009-the-sx1262-runs-from-the-main-loop-behind-a-bus-interface.md).

## Antenna

The 2.4 GHz radio is the nRF52840's own and uses the board's antenna. Which Wi-Fi channel to choose for the ESP32 is
on the
[Home IO Control page](https://github.com/laberning/home_io_control/blob/main/docs/2-4-ghz.md).
