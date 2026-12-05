"""Self-test for the firmware flags of the Makefile: python3 scripts/makefile_test.py

`make -n` prints what it would run without building anything.
"""

import os
import shutil
import subprocess
import sys
import tempfile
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


# A g++ that only records how it was called and creates the file named by -o: a build of every object and binary in
# a moment, so the tests below can look at what the next make would redo.
FAKE_GPP = """#!/bin/sh
out=
prev=
for arg in "$@"; do
  [ "$prev" = "-o" ] && out="$arg"
  prev="$arg"
done
case " $* " in *" -c "*) kind=compile ;; *) kind=link ;; esac
echo "$kind $out" >> "$FAKE_GPP_LOG"
mkdir -p "$(dirname "$out")"
: > "$out"
"""


class LinkingFollowsTheObjectList(unittest.TestCase):
    """A binary is relinked when the set of objects it links changes, not only when an object is newer."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="kite-make-"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        fake = self.tmp / "bin" / "g++"
        fake.parent.mkdir()
        fake.write_text(FAKE_GPP)
        fake.chmod(0o755)
        self.log = self.tmp / "calls.log"
        self.env = {**os.environ, "PATH": f"{fake.parent}:{os.environ['PATH']}", "FAKE_GPP_LOG": str(self.log)}
        self.makefile = os.environ.get("MAKEFILE_UNDER_TEST", "Makefile")
        self.variant = f"makefile_test_{os.getpid()}"
        self.addCleanup(shutil.rmtree, ROOT / "build" / "host" / self.variant, ignore_errors=True)
        self.tests = sorted(str(path.relative_to(ROOT)) for sub in ("unit", "sim", "loader")
                            for path in (ROOT / "tests" / sub).rglob("*_test.cpp"))
        self.assertGreater(len(self.tests), 2)

    def make(self, target, *variables):
        """Runs make for real (with the fake g++) and returns the calls it made: (kind, output) pairs."""
        self.log.write_text("")
        result = subprocess.run(["make", "-f", self.makefile, target, *variables], cwd=ROOT, env=self.env,
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        return [tuple(line.split(" ", 1)) for line in self.log.read_text().splitlines()]

    def build_tests(self, *variables):
        return self.make(f"build/host/{self.variant}/test_kite", f"HOST_VARIANT={self.variant}", *variables)

    @staticmethod
    def links(calls):
        return [out for kind, out in calls if kind == "link"]

    @staticmethod
    def compiles(calls):
        return [out for kind, out in calls if kind == "compile"]

    def test_a_deleted_test_file_relinks_the_binary_without_compiling(self):
        self.build_tests()
        calls = self.build_tests(f"TEST_SRCS={' '.join(self.tests[:-1])}")
        self.assertEqual(self.links(calls), [f"build/host/{self.variant}/test_kite"])
        self.assertEqual(self.compiles(calls), [])

    def test_an_added_test_file_is_compiled_and_linked(self):
        self.build_tests(f"TEST_SRCS={' '.join(self.tests[:-1])}")
        calls = self.build_tests()
        self.assertEqual(self.compiles(calls), [f"build/host/{self.variant}/obj/{self.tests[-1][:-4]}.o"])
        self.assertEqual(self.links(calls), [f"build/host/{self.variant}/test_kite"])

    def test_nothing_is_rebuilt_when_nothing_changed(self):
        self.build_tests()
        self.assertEqual(self.build_tests(), [])

    def test_changed_compile_flags_rebuild_every_object(self):
        first = self.build_tests()
        calls = self.build_tests("HOST_EXTRA_FLAGS=-DSOME_FLAG=1")
        self.assertEqual(sorted(self.compiles(calls)), sorted(self.compiles(first)))
        self.assertEqual(len(self.links(calls)), 1)

    def build_sim(self, *variables):
        """Builds the simulator in its own temporary object tree."""
        sim_dir = f"build/makefile_test_sim_{os.getpid()}"
        self.addCleanup(shutil.rmtree, ROOT / sim_dir, ignore_errors=True)
        return self.make(f"{sim_dir}/kite-sim", f"SIM_BUILD_DIR={sim_dir}", *variables)

    def test_the_simulator_relinks_when_an_object_leaves_its_list(self):
        loader = ["loader/loader.cpp", "loader/loader_core.cpp", "loader/sha256.cpp", "loader/state_record.cpp"]
        self.build_sim(f"LOADER_SRCS={' '.join(loader)}")
        calls = self.build_sim(f"LOADER_SRCS={' '.join(loader[:-1])}")
        self.assertEqual(len(self.links(calls)), 1)
        self.assertEqual(self.compiles(calls), [])
        self.assertEqual(self.build_sim(f"LOADER_SRCS={' '.join(loader[:-1])}"), [])

    def test_changed_simulator_flags_rebuild_every_simulator_object(self):
        first = self.build_sim()
        calls = self.build_sim("SIM_EXTRA_FLAGS=-DSOME_FLAG=1")
        self.assertEqual(sorted(self.compiles(calls)), sorted(self.compiles(first)))
        self.assertEqual(len(self.links(calls)), 1)
        self.assertEqual(self.build_sim("SIM_EXTRA_FLAGS=-DSOME_FLAG=1"), [])


if __name__ == "__main__":
    unittest.main()
