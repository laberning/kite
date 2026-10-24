"""PlatformIO pre-build step: wait longer for the board to come back after the 1200 bps reset.

After the touch the board re-enumerates as the bootloader's serial port. PlatformIO's own wait gives
up after 5 s, which a board whose USB device is shared into WSL2 through usbipd-win (it has to be
attached again, a few seconds) often misses. This waits up to UPLOAD_WAIT_S for the port to go away
and come back, or for a new one to appear, and then until it can be opened.
"""

import os
import sys
import time

UPLOAD_WAIT_S = 30  # how long the port may take to come back
VANISH_WAIT_S = 10  # a port that has not gone by then is taken to have re-enumerated too fast to see
SETTLE_S = 0.5  # after the port opens: the bootloader needs a moment before it answers the first DFU packet
POLL_S = 0.25


def wait_for_port(previous, known, list_ports, opens, *, clock=time.monotonic, sleep=time.sleep):
    """The port to upload to, or None when none came back in UPLOAD_WAIT_S.

    `previous` is the port the touch was sent to and `known` the ports that existed before it;
    `list_ports()` returns the ports now and `opens(port)` says whether one can be opened. A port that is
    new is the answer; so is `previous` once it has gone and come back (or, when it never seemed to go,
    after VANISH_WAIT_S: it re-enumerated faster than the polling). It is returned only once it opens.
    """
    started = clock()
    vanished = False
    port = None
    while port is None and clock() - started < UPLOAD_WAIT_S:
        now = list_ports()
        vanished = vanished or previous not in now
        fresh = [p for p in now if p not in known]
        if fresh:
            port = fresh[0]
        elif previous in now and (vanished or clock() - started > VANISH_WAIT_S):
            port = previous
        else:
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

    def wait_for_new_serial_port(env, before):
        """Replacement for PlatformIO's WaitForNewSerialPort: the name of the port to upload to."""
        print(f"Waiting for the new upload port (up to {UPLOAD_WAIT_S} s)...")
        previous = os.path.realpath(env.subst("$UPLOAD_PORT"))  # a /dev/serial/by-id/ link names the same device as /dev/ttyACMn
        port = wait_for_port(previous, [p["port"] for p in before], lambda: [p["port"] for p in list_serial_ports()], _opens)
        if port is None:
            sys.stderr.write(f"Error: the board did not come back on a serial port within {UPLOAD_WAIT_S} s. "
                             "Under WSL2, `usbipd attach --wsl --auto-attach` has to be running for it.\n")
            env.Exit(1)
        return port

    env.AddMethod(wait_for_new_serial_port, "WaitForNewSerialPort")  # noqa: F821
