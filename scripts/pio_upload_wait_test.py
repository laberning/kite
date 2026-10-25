"""Self-test for scripts/pio_upload_wait.py: python3 scripts/pio_upload_wait_test.py"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import pio_upload_wait as wait  # noqa: E402

APP = "USB VID:PID=239A:8051 SER=D9A0190E1EBF056B LOCATION=1-1:1.0"  # an ItsyBitsy's application
BOOT = "USB VID:PID=239A:0051 SER=D9A0190E1EBF056B LOCATION=1-1:1.0"  # the same board's bootloader


class Clock:
    """Time that only moves when something sleeps."""

    def __init__(self):
        self.now = 0.0

    def clock(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


def run(clock, ports, opens=lambda port: True, previous="/dev/ttyACM0", known=None, touch=None):
    """wait_for_port with `ports(now)` as the ports at a time (a dict of name to hardware id)."""
    known = {"/dev/ttyACM0": APP} if known is None else known
    return wait.wait_for_port(previous, known, lambda: ports(clock.now), opens, touch, clock=clock.clock,
                              sleep=clock.sleep)


class WaitForPort(unittest.TestCase):
    def test_the_bootloader_on_the_same_node_is_the_answer(self):
        clock = Clock()
        port = run(clock, lambda t: {"/dev/ttyACM0": APP} if t < 1 else {} if t < 6 else {"/dev/ttyACM0": BOOT})
        self.assertEqual(port, "/dev/ttyACM0")
        self.assertGreaterEqual(clock.now, 6)

    def test_the_bootloader_on_a_new_node_is_the_answer(self):
        clock = Clock()
        port = run(clock, lambda t: {"/dev/ttyACM0": APP} if t < 2 else {"/dev/ttyACM1": BOOT})
        self.assertEqual(port, "/dev/ttyACM1")

    def test_a_new_port_with_the_applications_identity_is_not_taken(self):
        clock = Clock()
        port = run(clock, lambda t: {"/dev/ttyACM0": APP} if t < 2 else {"/dev/ttyACM1": APP} if t < 5
                   else {"/dev/ttyACM1": BOOT})
        self.assertEqual(port, "/dev/ttyACM1")
        self.assertGreaterEqual(clock.now, 5)

    def test_the_application_coming_back_is_touched_again_until_the_bootloader_is_seen(self):
        clock = Clock()
        touched = []

        def ports(t):
            if t < 1:
                return {"/dev/ttyACM0": APP}
            if t < 10:
                return {}  # the bootloader runs, but is not attached in time
            if not touched:
                return {"/dev/ttyACM0": APP}  # it gave up: the application is back
            if t < 15:
                return {}  # the second touch: the board restarts
            return {"/dev/ttyACM0": BOOT}

        port = run(clock, ports, touch=touched.append)
        self.assertEqual(touched, ["/dev/ttyACM0"])
        self.assertEqual(port, "/dev/ttyACM0")

    def test_after_the_last_touch_the_application_ends_the_wait(self):
        clock = Clock()
        touched = []
        port = run(clock, lambda t: {} if int(t) % 8 < 4 else {"/dev/ttyACM0": APP}, touch=touched.append)
        self.assertIsNone(port)
        self.assertEqual(len(touched), wait.TOUCHES - 1)
        self.assertLess(clock.now, wait.UPLOAD_WAIT_S)

    def test_without_a_touch_the_application_coming_back_ends_the_wait(self):
        clock = Clock()
        self.assertIsNone(run(clock, lambda t: {} if t < 5 else {"/dev/ttyACM0": APP}))
        self.assertLess(clock.now, 6)

    def test_without_an_identity_the_same_port_after_it_went_away_and_came_back_is_the_answer(self):
        clock = Clock()
        port = run(clock, lambda t: {} if 1 <= t < 6 else {"/dev/ttyACM0": "n/a"}, known={"/dev/ttyACM0": "n/a"})
        self.assertEqual(port, "/dev/ttyACM0")
        self.assertGreaterEqual(clock.now, 6)  # not before it was back

    def test_without_an_identity_a_port_that_never_seemed_to_go_is_taken_after_the_vanish_wait(self):
        clock = Clock()
        port = run(clock, lambda t: {"/dev/ttyACM0": "n/a"}, known={"/dev/ttyACM0": "n/a"})
        self.assertEqual(port, "/dev/ttyACM0")
        self.assertGreater(clock.now, wait.VANISH_WAIT_S)
        self.assertLess(clock.now, wait.VANISH_WAIT_S + 2)

    def test_no_port_in_time_is_none(self):
        clock = Clock()
        self.assertIsNone(run(clock, lambda t: {}))
        self.assertGreaterEqual(clock.now, wait.UPLOAD_WAIT_S)

    def test_a_port_is_returned_only_once_it_opens(self):
        clock = Clock()
        attempts = []

        def opens(port):
            attempts.append(port)
            return len(attempts) >= 3

        self.assertEqual(run(clock, lambda t: {"/dev/ttyACM1": BOOT}, opens), "/dev/ttyACM1")
        self.assertEqual(len(attempts), 3)

    def test_a_port_that_never_opens_is_none(self):
        clock = Clock()
        self.assertIsNone(run(clock, lambda t: {"/dev/ttyACM1": BOOT}, lambda port: False))
        self.assertLessEqual(clock.now, wait.UPLOAD_WAIT_S + wait.POLL_S)

    def test_a_board_left_in_its_bootloader_is_the_answer_at_once(self):
        clock = Clock()
        touched = []
        port = run(clock, lambda t: {"/dev/ttyACM0": BOOT}, known={"/dev/ttyACM0": BOOT}, touch=touched.append)
        self.assertEqual(port, "/dev/ttyACM0")
        self.assertEqual(touched, [])
        self.assertLess(clock.now, 1)

    def test_a_bootloader_id_has_bit_15_of_the_product_id_clear(self):
        self.assertTrue(wait.is_bootloader_id("239A:0052"))
        self.assertTrue(wait.is_bootloader_id("2886:0045"))
        self.assertFalse(wait.is_bootloader_id("239A:8051"))
        self.assertFalse(wait.is_bootloader_id(None))

    def test_the_usb_identity_is_read_from_the_hardware_id(self):
        self.assertEqual(wait.usb_id(APP), "239A:8051")
        self.assertEqual(wait.usb_id("usb vid:pid=2886:0045"), "2886:0045")
        self.assertIsNone(wait.usb_id("n/a"))
        self.assertIsNone(wait.usb_id(None))


if __name__ == "__main__":
    unittest.main()
