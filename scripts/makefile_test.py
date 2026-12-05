"""Self-test for the firmware flags of the Makefile: python3 scripts/makefile_test.py

`make -n` prints what it would run without building anything.
"""

import subprocess
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import combined_uf2  # noqa: E402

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

    def test_loader_uf2_builds_the_application_and_the_loader_and_merges_them(self):
        result = subprocess.run(["make", "-n", "loader-uf2", "BOARD=xiao_nrf52840_sx1262"], cwd=ROOT,
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0)
        self.assertIn("-e xiao_nrf52840_sx1262 -e loader_xiao_nrf52840_sx1262", result.stdout)
        self.assertIn("scripts/combined_uf2.py --board xiao_nrf52840_sx1262", result.stdout)
        self.assertIn("build/loader/kite-loader-xiao_nrf52840_sx1262.uf2", result.stdout)

    def test_uf2_gives_the_combined_image_because_an_application_alone_would_not_start(self):
        result = subprocess.run(["make", "-n", "uf2", "BOARD=xiao_nrf52840", "UF2_DRIVE=/mnt/x"], cwd=ROOT,
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0)
        self.assertIn("scripts/combined_uf2.py --board xiao_nrf52840", result.stdout)
        self.assertIn('cp "build/loader/kite-loader-xiao_nrf52840.uf2" "/mnt/x/"', result.stdout)
        self.assertNotIn("firmware.uf2", result.stdout)

    def test_upload_builds_the_loader_first_because_the_image_it_sends_holds_it(self):
        result = subprocess.run(["make", "-n", "upload", "BOARD=xiao_nrf52840"], cwd=ROOT, capture_output=True,
                                text=True, check=False)
        self.assertEqual(result.returncode, 0)
        self.assertLess(result.stdout.index("-e loader_xiao_nrf52840"), result.stdout.index("scripts/upload.sh"))

    def test_upload_keeps_the_loader_image_where_the_upload_runs_clean_up_does_not_reach(self):
        # The upload run has another PLATFORMIO_UPLOAD_PORT than the build of the loader, so PlatformIO cleans every
        # build directory in it: the loader's hex must have been copied out of .pio/build by then.
        result = subprocess.run(["make", "-n", "upload", "BOARD=xiao_nrf52840"], cwd=ROOT, capture_output=True,
                                text=True, check=False)
        kept = combined_uf2.loader_image_path(ROOT, "xiao_nrf52840").relative_to(ROOT)
        self.assertIn(f"build/loader/{kept.name}", result.stdout)
        self.assertLess(result.stdout.index(kept.name), result.stdout.index("scripts/upload.sh"))
        self.assertNotIn(".pio", str(kept))
        self.assertIn("loader_image_path", (ROOT / "scripts" / "pio_combined_dfu.py").read_text())

    def test_upload_uf2_builds_the_combined_uf2_and_copies_it_to_the_named_drive(self):
        result = subprocess.run(["make", "-n", "upload-uf2", "BOARD=xiao_nrf52840", "UF2_DRIVE=/mnt/e"], cwd=ROOT,
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0)
        self.assertLess(result.stdout.index("scripts/combined_uf2.py"), result.stdout.index("scripts/upload_uf2.sh"))
        self.assertIn('scripts/upload_uf2.sh "build/loader/kite-loader-xiao_nrf52840.uf2" "/mnt/e"', result.stdout)

    def test_upload_uf2_without_a_drive_is_refused_before_anything_is_copied(self):
        result = subprocess.run(["make", "upload-uf2", "-o", "loader-uf2", "BOARD=xiao_nrf52840"], cwd=ROOT,
                                capture_output=True, text=True, check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("UF2_DRIVE", result.stderr)

    def test_release_files_hands_the_converter_to_the_script_that_makes_both_files(self):
        result = subprocess.run(["make", "-n", "release-files"], cwd=ROOT, capture_output=True, text=True, check=False)
        self.assertIn("scripts/release_files.py --out build/release --uf2conv", result.stdout)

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

    def test_build_all_builds_every_boards_loader(self):
        result = subprocess.run(["make", "-n", "build-all"], cwd=ROOT, capture_output=True, text=True, check=False)
        for board in ("itsybitsy_nrf52840", "xiao_nrf52840", "xiao_nrf52840_sx1262", "feather_nrf52840"):
            self.assertIn(f"-e loader_{board}", result.stdout)

    def test_the_full_check_measures_the_loaders_against_their_reserve(self):
        result = subprocess.run(["make", "-n", "loader-size"], cwd=ROOT, capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0)
        self.assertIn("scripts/loader_size.py", result.stdout)
        check = subprocess.run(["make", "-n", "check"], cwd=ROOT, capture_output=True, text=True, check=False)
        self.assertIn("scripts/loader_size.py", check.stdout)

    def test_the_sx1262_board_is_its_own_platformio_environment_with_its_own_define(self):
        ini = (ROOT / "platformio.ini").read_text()
        section = ini.split("[env:xiao_nrf52840_sx1262]")[1].split("[env:")[0]
        self.assertIn("-DKITE_BOARD_XIAO_NRF52840_SX1262", section)
        self.assertIn("board = seeed_xiao_nrf52840", section)


if __name__ == "__main__":
    unittest.main()
