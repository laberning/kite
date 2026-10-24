"""Self-test for scripts/pio_upload_wait.py: python3 scripts/pio_upload_wait_test.py"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import pio_upload_wait as wait  # noqa: E402


class Clock:
    """Time that only moves when something sleeps."""

    def __init__(self):
        self.now = 0.0

    def clock(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


def run(clock, ports, opens=lambda port: True, previous="/dev/ttyACM0", known=("/dev/ttyACM0",)):
    """wait_for_port with `ports(now)` as the list of ports at a time."""
    return wait.wait_for_port(previous, list(known), lambda: ports(clock.now), opens, clock=clock.clock, sleep=clock.sleep)


class WaitForPort(unittest.TestCase):
    def test_a_new_port_is_the_answer(self):
        clock = Clock()
        port = run(clock, lambda t: ["/dev/ttyACM0"] if t < 2 else ["/dev/ttyACM1"])
        self.assertEqual(port, "/dev/ttyACM1")

    def test_the_same_port_after_it_went_away_and_came_back_is_the_answer(self):
        clock = Clock()
        port = run(clock, lambda t: [] if 1 <= t < 6 else ["/dev/ttyACM0"])
        self.assertEqual(port, "/dev/ttyACM0")
        self.assertGreaterEqual(clock.now, 6)  # not before it was back

    def test_a_port_that_never_seemed_to_go_is_taken_after_the_vanish_wait(self):
        clock = Clock()
        port = run(clock, lambda t: ["/dev/ttyACM0"])
        self.assertEqual(port, "/dev/ttyACM0")
        self.assertGreater(clock.now, wait.VANISH_WAIT_S)
        self.assertLess(clock.now, wait.VANISH_WAIT_S + 2)

    def test_no_port_in_time_is_none(self):
        clock = Clock()
        self.assertIsNone(run(clock, lambda t: []))
        self.assertGreaterEqual(clock.now, wait.UPLOAD_WAIT_S)

    def test_a_port_is_returned_only_once_it_opens(self):
        clock = Clock()
        attempts = []

        def opens(port):
            attempts.append(port)
            return len(attempts) >= 3

        self.assertEqual(run(clock, lambda t: ["/dev/ttyACM1"], opens), "/dev/ttyACM1")
        self.assertEqual(len(attempts), 3)

    def test_a_port_that_never_opens_is_none(self):
        clock = Clock()
        self.assertIsNone(run(clock, lambda t: ["/dev/ttyACM1"], lambda port: False))
        self.assertLessEqual(clock.now, wait.UPLOAD_WAIT_S + wait.POLL_S)


if __name__ == "__main__":
    unittest.main()
