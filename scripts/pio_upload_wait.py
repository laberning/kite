"""PlatformIO pre-build step: wait for the board's bootloader after the 1200 bps reset.

After the touch the board restarts in its bootloader, which offers a serial port of its own: another USB product id
(the application's with bit 15 clear on the Adafruit and Seeed nRF52840 boards), often on the same device node. Under WSL2
the USB device is shared through usbipd-win and has to be attached again, which takes 5 to 10 s, and the bootloader's
serial DFU waits only about as long before it starts the application again. PlatformIO's own wait (5 s, any port)
then either gives up or takes the application's port for the bootloader's, and the DFU tool times out.

This waits up to UPLOAD_WAIT_S for a port whose USB identity differs from the application's, and only then until it
opens. When the application's identity comes back instead, the bootloader was missed: the port is touched again, up to
TOUCHES times in all. A board whose identity cannot be read falls back to the port that went away and came back.
"""

import os
import re
import sys
import time

UPLOAD_WAIT_S = 60  # how long the bootloader may take to appear, over all touches
TOUCHES = 3  # 1200 bps touches in all, the one PlatformIO sent included
VANISH_WAIT_S = 10  # without an identity: a port that has not gone by then is taken to have re-enumerated unseen
SETTLE_S = 0.5  # after the port opens: the bootloader needs a moment before it answers the first DFU packet
POLL_S = 0.1  # the bootloader's port can be there for only a few seconds, so look often

_USB_ID = re.compile(r"VID:PID=([0-9A-F]{4}:[0-9A-F]{4})", re.IGNORECASE)


def usb_id(hwid):
    """The "VVVV:PPPP" of a port's hardware id (pyserial's `hwid`), upper case; None when it has none."""
    match = _USB_ID.search(hwid or "")
    return match.group(1).upper() if match else None


def is_bootloader_id(identity):
    """True for the USB identity of a bootloader: on the Adafruit and Seeed nRF52840 boards its product id has bit 15
    clear, the application's has it set (239A:8051 and 239A:0051 or 0052 for an ItsyBitsy, 2886:8045 and 2886:0045 for
    a XIAO)."""
    return identity is not None and not int(identity.split(":")[1], 16) & 0x8000


def wait_for_port(previous, known, list_ports, opens, touch=None, *, clock=time.monotonic, sleep=time.sleep):
    """The port to upload to, or None when the bootloader did not appear in UPLOAD_WAIT_S.

    `previous` is the port the touch was sent to and `known` the ports before it, as `list_ports()` returns them: a
    dict of port name to hardware id. `opens(port)` says whether a port can be opened, and `touch(port)` sends the
    1200 bps touch again. The answer is a port whose USB identity differs from the application's: a new port, or
    `previous` once it came back as the bootloader. When `previous` comes back with the application's identity, the
    bootloader gave up before it was seen, and it is touched again, up to TOUCHES in all. Without an identity for
    `previous`, the port that went away and came back is the answer (or, when it never seemed to go, `previous` after
    VANISH_WAIT_S). A `previous` that already has a bootloader's identity (is_bootloader_id(): the board was left in its
    bootloader) is the answer as it is. A port is returned only once it opens.
    """
    started = clock()
    app_id = usb_id(known.get(previous))
    touches = 1
    vanished = False
    port = previous if is_bootloader_id(app_id) else None
    while port is None and clock() - started < UPLOAD_WAIT_S:
        now = list_ports()
        vanished = vanished or previous not in now
        fresh = [p for p in now if p not in known]
        if app_id is not None:
            bootloader = [p for p in now if (p in fresh or p == previous) and usb_id(now[p]) not in (None, app_id)]
            if bootloader:
                port = bootloader[0]
                break
            if vanished and usb_id(now.get(previous)) == app_id:
                if touch is None or touches >= TOUCHES:
                    break
                touches += 1
                vanished = False
                touch(previous)  # the application is back: the bootloader gave up before the port was attached
        elif fresh:
            port = fresh[0]
            break
        elif previous in now and (vanished or clock() - started > VANISH_WAIT_S):
            port = previous
            break
        sleep(POLL_S)
    while port is not None and clock() - started < UPLOAD_WAIT_S:
        if opens(port):  # a port that exists is not yet one that opens
            sleep(SETTLE_S)
            return port
        sleep(POLL_S)
    return None


try:
    Import("env")  # noqa: F821  (provided by PlatformIO's SCons)
except NameError:
    env = None  # imported by the tests

if env is not None:
    from platformio.public import list_serial_ports
    from serial import Serial, SerialException

    def _opens(port):
        try:
            Serial(port).close()
            return True
        except SerialException:
            return False

    def _ports():
        return {p["port"]: p.get("hwid", "") for p in list_serial_ports()}

    def wait_for_new_serial_port(env, before):
        """Replacement for PlatformIO's WaitForNewSerialPort: the name of the port to upload to."""
        print(f"Waiting for the bootloader's upload port (up to {UPLOAD_WAIT_S} s)...")
        previous = os.path.realpath(env.subst("$UPLOAD_PORT"))  # a /dev/serial/by-id/ link names the same device as /dev/ttyACMn
        known = {p["port"]: p.get("hwid", "") for p in before}

        def touch(port):
            print(f"The application came back before the bootloader was seen; touching {port} again")
            env.TouchSerialPort(port, 1200)

        port = wait_for_port(previous, known, _ports, _opens, touch)
        if port is None:
            sys.stderr.write(f"Error: the board's bootloader did not appear on a serial port within {UPLOAD_WAIT_S} s. "
                             "Under WSL2, `usbipd attach --wsl --auto-attach` has to be running for it.\n")
            env.Exit(1)
        return port

    env.AddMethod(wait_for_new_serial_port, "WaitForNewSerialPort")  # noqa: F821
