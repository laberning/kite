# Flashing

Put a Kite release image on a board, check that it runs, and update it later. You need the board, a USB cable and a
computer; no tools and no serial port are needed. To build the firmware yourself, see
[Development](development.md).

## Get the files

1. Open the [Releases](https://github.com/laberning/kite/releases) page and pick the latest release.
2. Download the `.uf2` file for your board. The file name is `kite-<version>-<image>.uf2`, and the release notes list
   which file belongs to which board. The image names are those of the table in [Boards](boards.md#pins-of-each-board).
3. The release has a second file per board, `kite-<version>-<image>.image`. You need it only to update a board without
   USB, see [Update over the wires](#update-over-the-wires).
4. Check the files against `SHA256SUMS` from the same release if you want to be sure they arrived intact.

A release names the Bridle protocol version it speaks in its notes. The ESP32 and the board have to speak the same
version. The latest Kite release and the latest Home IO Control do, so take both. If the two differ, Home IO
Control's log says so at its first start and names both versions.

## Install with the UF2

The `.uf2` holds two programs: the update loader and Kite. The loader is a small program in front of Kite that can take
a new Kite over the board's UART wires, so that you need USB only for this first install. You install both together.

1. Connect the board to the computer with a USB cable that carries data.
2. Double-tap the board's reset button. The board restarts as a USB drive instead of running its firmware.
3. Drag the `.uf2` file onto that drive. The board restarts by itself with the new firmware, and the drive goes away.

The board's own bootloader does this, so a UF2 image works the same on a Linux, macOS or Windows computer, and under
WSL2 as well (the drive is a Windows drive there).

The image fits the bootloader a board ships with: Adafruit's UF2 bootloader with SoftDevice S140 6.1.1 on the
ItsyBitsy and the Feather, and Seeed's with S140 7.3.0 on the XIAO. The images are built for those bootloaders.

Install the `.uf2` even if the board already runs a Kite without the loader: of the two release files, only the `.uf2`
carries the loader; the `.image` is Kite alone. A build of your own installs the same three parts with `make upload` or
`make upload-uf2`, see [Development](development.md).

An update over the wires assumes that the board's bootloader does not check a checksum of the installed image at every
start. The Adafruit and Seeed bootloaders of the supported boards store none, and the UF2 and the serial update both leave
the board able to take an update. A bootloader that did store one would stay in its update mode after the first update, and
the board would need a new install by UF2.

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

## Update over the wires

A board installed with the UF2 can take a new Kite over the UART that joins it to the ESP32, without USB. A host that
speaks the update messages of the Bridle protocol (spec §3.3) sends the board's `.image` file: the host asks Kite to
enter the loader with `enter_loader`, the loader checks the file's header against its board, stores the firmware and
checks its SHA-256, and starts it only when it matches. The loader takes only the image of its own board. After the
update the board runs the new firmware; restart the ESP32 so that it starts the conversation again.

While the board restarts into the loader, its transmit pin is not yet driven and the ESP32's receive pin can read stray bytes. Kite and its loader put a delimiter byte in front of every frame, so such a byte costs one dropped frame and the loader's first message, its `ready`, still arrives; they also keep their transmit pin idle for two character times before they send. Hold the ESP32's receive pin high with its internal pull-up, as [the Bridle specification](https://github.com/laberning/bridle/blob/main/SPECIFICATION.md#21-transport-bindings) asks of both sides; a host that still misses the `ready` asks with `hello`.

The update runs over the UART only. Kite refuses `enter_loader` over USB with `error(unsupported)` and keeps running, because the loader has no USB port: a board is never left without its USB serial port by a host that asks for the loader there ([ADR 0020](adr/0020-kite-states-per-link-whether-the-loader-serves-it.md)).

Without a host that does this, update the way you installed: drag the new `.uf2` onto the bootloader drive. That
replaces the loader as well, which is harmless.

If power fails or the wires break during an update, the board comes back in the loader with no valid firmware and takes
the update again. Nothing is left half installed.

## When a board does not start

The bootloader is separate from the loader and from Kite, and a double tap of reset starts it whatever they do. If a
board does not run, double-tap reset and install the `.uf2` again. Kite does not use a hardware watchdog, so a board
that hangs stays hung until the ESP32's reset wire or a power cycle restarts it
([ADR 0006](adr/0006-no-hardware-watchdog.md)).

A board can also sit in the loader: it was asked to update and the update did not finish, or it holds no valid
firmware. While it runs, the loader reports its own version (not Kite's) as its `fw_version`. The loader speaks only over the UART wires. The loader opens no USB serial port, so a program on the computer
finds nothing. One reset (the reset button, the reset wire or a power cycle) starts Kite again when the board
holds a valid firmware, and an update that was left unfinished leaves none. Send the update again from the host, or
double-tap reset and install the `.uf2`. How the loader decides is in [ADR 0018](adr/0018-the-loader-serves-the-update-messages-and-never-hangs.md).
