# Architecture Decision Records

Each file records one decision: the problem, the options weighed, what was chosen and what it costs.

| # | Decision | In short |
|---|---|---|
| [0001](0001-platformio-with-the-adafruit-nrf52-core.md) | PlatformIO with the Adafruit nRF52 core | The build system ESPHome users know, the boards' own bootloader, and nrfx for everything timing-critical |
| [0002](0002-kite-takes-the-bridle-release-artefacts.md) | Kite takes the Bridle release artefacts | The generated headers committed and hash-checked, the Python tools pinned as the release's wheel, one reviewable commit per update |
| [0003](0003-the-core-runs-on-hal-interfaces.md) | The core runs on HAL interfaces; a simulator and the ports implement them; chip facts live in models | One core under test on the host, the same radio described once for the port and the simulator |
| [0004](0004-kite-answers-bridle-on-uart-and-usb-cdc.md) | Kite answers Bridle on both the UART and USB CDC-ACM | One build for the deployment and the bench; the first valid command picks the host link, the other answers `link_in_use`; a reset, a closed USB port or 60 s of silence plus a `hello` frees it |
| [0005](0005-commands-run-in-short-critical-sections.md) | Commands run in short critical sections; radio events are queued from ISRs in the order they happen | One rule for the shared core state, the same on the chip and in the simulator, with a 100 µs budget |
| [0006](0006-no-hardware-watchdog.md) | Kite runs no hardware watchdog | The watchdog outlives the reset into the bootloader and breaks serial DFU and `enter_bootloader`; recovery is the host's |
| [0008](0008-the-uart-baud-rate-is-a-build-option.md) | The UART baud rate is a build option | 1 Mbaud by default; any build may name 115200 to 921600 at build time, and the host's UART setting must match |
| [0009](0009-the-sx1262-runs-from-the-main-loop-behind-a-bus-interface.md) | The SX1262 runs from the main loop behind a bus interface | The chip's sequences are host-tested over a scripted bus, no SPI in a critical section, and DIO1 edges are timestamped by hardware |
| [0010](0010-a-signal-reading-is-taken-on-request-and-its-reply-waits-for-it.md) | A signal reading is taken on request, and its reply waits for it | Fresh readings on both radios, replies in command order, a scan dwell extended once for a reading, supersedes the cached reading of ADR 0009 |
| [0011](0011-a-reboot-waits-for-the-last-byte-to-leave-the-link.md) | A reboot waits for the last byte to leave the link | The drain bound is the link's longest withholding time plus the drain time; "left" is the host's last IN packet on USB and the last stop bit on the UART; amends ADR 0005 |
| [0012](0012-every-accepted-command-has-a-slot-for-its-reply.md) | Every accepted command has a slot for its reply, whatever the host leaves unread | Events take a slot only while the queue, replies included, is shorter than `EVENT_CAPACITY`, so the reply reserve is never theirs; refines ADR 0005's queue |
| [0013](0013-a-frame-the-radio-could-not-deliver-intact-is-counted.md) | A frame the radio could not deliver intact is counted | Every received frame is reported or counted; END before the next FRAMESTART, delivered only if not overwritten, a lost frame counted in `rx_abort` |
| [0014](0014-the-end-capture-never-spends-time-between-two-strobe-slots.md) | The END capture takes no hardware step between two strobe slots | The capture is already off for a slot and switched on only after a main frame has ended, so the 20 µs a carrier's slots leave stay free; amends ADR 0013 |
| [0015](0015-the-uart-receiver-is-never-stopped.md) | The UART receiver is never stopped | Partial buffers are handed over by a hardware byte count (TIMER1 through PPI), so no host byte is lost at a flush; lost input is counted in `link_err`; amends ADR 0008 |
| [0016](0016-real-devices-answer-through-the-868-mhz-radio.md) | Real devices answer through the 868 MHz radio | A Somfy Izymo dimmer and a Somfy Sunea io awning answered through the XIAO with the Wio-SX1262 behind a Home IO Control hub; still for testing and development; amends ADR 0009 |
