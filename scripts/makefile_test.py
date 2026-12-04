"""Self-test for the firmware flags of the Makefile: python3 scripts/makefile_test.py

`make -n` prints what it would run without building anything.
"""

import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).parent.parent


def make_n(*variables):
    return subprocess.run(["make", "-n", "build", "BOARD=xiao_nrf52840", *variables], cwd=ROOT,
                          capture_output=True, text=True, check=False)


class FirmwareFlags(unittest.TestCase):
    def test_a_release_build_has_no_development_flags(self):
        result = make_n()
        self.assertEqual(result.returncode, 0)
        self.assertNotIn("KITE_DEV", result.stdout)

    def test_a_development_build_names_its_flags(self):
        result = make_n("KITE_DEV=1")
        self.assertIn("-DKITE_LOG_LEVEL=4 -DKITE_DEV=1", result.stdout)
        self.assertNotIn("KITE_UART_BAUD", result.stdout)

    def test_a_development_build_can_take_the_release_log_level(self):
        result = make_n("KITE_DEV=1", "KITE_LOG_LEVEL=2")
        self.assertIn("-DKITE_LOG_LEVEL=2 -DKITE_DEV=1", result.stdout)

    def test_a_development_build_can_name_the_uart_rate_too(self):
        result = make_n("KITE_DEV=1", "KITE_UART_BAUD=921600")
        self.assertEqual(result.returncode, 0)
        self.assertIn("-DKITE_UART_BAUD=921600", result.stdout)

    def test_a_release_build_can_name_the_uart_rate(self):
        result = make_n("KITE_UART_BAUD=921600")
        self.assertEqual(result.returncode, 0)
        self.assertIn('PLATFORMIO_BUILD_FLAGS="-DKITE_UART_BAUD=921600"', result.stdout)
        self.assertNotIn("KITE_DEV", result.stdout)

    def test_the_nrf52840_rssi_settle_is_a_build_override_for_a_sweep(self):
        result = make_n("KITE_NRF_RSSI_SETTLE_US=400")
        self.assertEqual(result.returncode, 0)
        self.assertIn("-DKITE_NRF_RSSI_SETTLE_US=400", result.stdout)
        self.assertNotIn("-DKITE_RSSI_SETTLE_US", result.stdout, "the SX1262's settle is a different constant")
        self.assertNotIn("KITE_NRF_RSSI_SETTLE_US", make_n().stdout)

    def test_the_nrf52840_rssi_spin_is_a_measuring_build_flag_and_off_by_default(self):
        result = make_n("KITE_NRF_RSSI_SPIN=1", "KITE_RSSI_PROBE=1")
        self.assertEqual(result.returncode, 0)
        self.assertIn("-DKITE_NRF_RSSI_SPIN=1", result.stdout)
        self.assertIn("-DKITE_RSSI_PROBE=1", result.stdout)
        self.assertNotIn("KITE_NRF_RSSI_SPIN", make_n().stdout)
        self.assertNotIn("KITE_NRF_RSSI_SPIN", make_n("KITE_RSSI_PROBE=1").stdout)

    def test_handover_builds_the_application_and_the_loader_and_merges_them(self):
        result = subprocess.run(["make", "-n", "handover-uf2"], cwd=ROOT, capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0)
        self.assertIn("-e xiao_nrf52840_sx1262_handover", result.stdout)
        self.assertIn("-e xiao_nrf52840_loader_handover", result.stdout)
        self.assertIn("scripts/handover_uf2.py", result.stdout)

    def test_a_measuring_build_is_never_released(self):
        for variables in (["KITE_RSSI_PROBE=1"], ["KITE_RSSI_PROBE=1", "KITE_NRF_RSSI_SPIN=1"], ["KITE_DEV=1"]):
            result = subprocess.run(["make", "-n", "release-files", *variables], cwd=ROOT, capture_output=True,
                                    text=True, check=False)
            self.assertNotEqual(result.returncode, 0, variables)
            self.assertIn("never released", result.stderr)
            self.assertNotIn("pio.sh", result.stdout, "refused before anything is built")
        result = subprocess.run(["make", "-n", "release-files"], cwd=ROOT, capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)


class Boards(unittest.TestCase):
    def test_build_all_builds_the_sx1262_environment_too(self):
        result = subprocess.run(["make", "-n", "build-all"], cwd=ROOT, capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0)
        self.assertIn("-e xiao_nrf52840_sx1262", result.stdout)
        self.assertIn("-e xiao_nrf52840 ", result.stdout + " ")  # the plain board stays

    def test_the_sx1262_board_is_its_own_platformio_environment_with_its_own_define(self):
        ini = (ROOT / "platformio.ini").read_text()
        section = ini.split("[env:xiao_nrf52840_sx1262]")[1].split("[env:")[0]
        self.assertIn("-DKITE_BOARD_XIAO_NRF52840_SX1262", section)
        self.assertIn("board = seeed_xiao_nrf52840", section)


if __name__ == "__main__":
    unittest.main()
