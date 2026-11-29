# Flashing

Put a Kite release image on a board, check that it runs, and update it later. You need the board, a USB cable and a
computer; no tools and no serial port are needed. To build the firmware yourself, see
[Development](development.md).

## Get the image

1. Open the [Releases](https://github.com/laberning/kite/releases) page and pick the latest release.
2. Download the `.uf2` file for your board. The file name is `kite-<version>-<image>.uf2`, and the release notes list
   which file belongs to which board. The image names are those of the table in [Boards](boards.md#pins-of-each-board).
3. Check the file against `SHA256SUMS` from the same release if you want to be sure it arrived intact.

A release names the Bridle protocol version it speaks in its notes. The ESP32 and the board have to speak the same
version. The latest Kite release and the latest Home IO Control do, so take both. If the two differ, Home IO
Control's log says so at its first start and names both versions.

## Put it on the board

1. Connect the board to the computer with a USB cable that carries data.
2. Double-tap the board's reset button. The board restarts as a USB drive instead of running its firmware.
3. Drag the `.uf2` file onto that drive. The board restarts by itself with the new firmware, and the drive goes away.

The board's own bootloader does this, so a UF2 image works the same on a Linux, macOS or Windows computer, and under
WSL2 as well (the drive is a Windows drive there).

The image fits the bootloader a board ships with: Adafruit's UF2 bootloader with SoftDevice S140 6.1.1 on the
ItsyBitsy and the Feather, and Seeed's with S140 7.3.0 on the XIAO. The images are built for those bootloaders.

## Check that it runs

Wire the board to the ESP32 as described in [Boards](boards.md). The board's LED blinks until a host has sent it a
valid command, then stays on. With Home IO Control as host, its log names the board and the firmware version
at its [first start](https://github.com/laberning/home_io_control/blob/main/docs/2-4-ghz.md#first-start), and the
version is the one in the file name. If the log says the co-processor never answers, check the
wiring first, then that the ESP32 runs the same baud rate as the board; the
[Home IO Control troubleshooting page](https://github.com/laberning/home_io_control/blob/main/docs/troubleshooting.md)
has the other messages.

Do not leave a program that talks to the board over USB (a serial monitor that sends commands, a bench script)
running while the ESP32 is connected: the board gives its host link to the first one that sends a valid command, and
answers the other with `link_in_use`. Close the program or press reset. The details are in
[Development](development.md#firmware-on-the-bench).

## Update

Flash the new image the same way. After the update the board runs the new firmware; restart the ESP32 so that it
starts the conversation again.

## When a board does not start

The bootloader is separate from the firmware, and a double tap of reset starts it whatever the firmware does. If a
board does not run, double-tap reset and flash the image again. Kite does not use a hardware watchdog, so a board
that hangs stays hung until the ESP32's reset wire or a power cycle restarts it
([ADR 0006](adr/0006-no-hardware-watchdog.md)).
