"""Self-test for scripts/release_files.py: build/tools/venv/bin/python scripts/release_files_test.py"""

import hashlib
import io
import re
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

from bridle import bridle

sys.path.insert(0, str(Path(__file__).parent))
import combined_uf2_test as uf2_fixtures  # noqa: E402
import layout_header  # noqa: E402
import loader_version  # noqa: E402
import release_files as release  # noqa: E402
import state_record  # noqa: E402

ROOT = Path(__file__).parent.parent
BOARDS = ["feather_nrf52840", "xiao_nrf52840"]
APP = {"feather_nrf52840": b"\x11" * 64, "xiao_nrf52840": b"\x22" * 96}


class ReleaseFiles(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        tmp = Path(self.tmp.name)
        self.build = tmp / "build"
        self.out = tmp / "release"
        self.uf2conv = uf2_fixtures.CombinedUf2.converter(tmp)
        for board in BOARDS:
            layout = layout_header.layout_of(layout_header.softdevice_of((ROOT / "platformio.ini").read_text(), board))
            for env, address, data in ((board, layout["app_origin"], APP[board]),
                                       (f"loader_{board}", layout["loader_origin"], b"\x00" * 32)):
                (self.build / env).mkdir(parents=True)
                uf2_fixtures.write_hex(self.build / env / "firmware.hex", address, data)

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, boards=BOARDS, version="0.11.0"):
        return release.write_release(version, boards, self.build, self.out, (0, 11), self.uf2conv)

    def test_each_board_gets_a_combined_uf2_and_an_application_image_and_both_are_hashed(self):
        written = self.write()
        self.assertEqual([p.name for p in written], ["kite-0.11.0-feather_nrf52840.uf2", "kite-0.11.0-feather_nrf52840.image",
                                                     "kite-0.11.0-xiao_nrf52840.uf2", "kite-0.11.0-xiao_nrf52840.image"])
        sums = (self.out / "SHA256SUMS").read_text().splitlines()
        self.assertEqual(sums, [f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.name}" for p in written])

    def test_the_image_is_the_application_behind_a_header_that_names_its_board_version_protocol_and_hash(self):
        self.write()
        header, body = bridle.read_image((self.out / "kite-0.11.0-xiao_nrf52840.image").read_bytes())
        self.assertEqual(body, APP["xiao_nrf52840"])
        self.assertEqual((header["board"], header["fw_version"]), ("xiao-nrf52840", "0.11.0"))
        self.assertEqual((header["app_proto_major"], header["app_proto_minor"]), (0, 11))
        self.assertEqual(header["sha256"], hashlib.sha256(APP["xiao_nrf52840"]).hexdigest())

    def test_the_sx1262_board_is_named_by_its_own_board_name(self):
        self.assertEqual(release.board_name(ROOT, "xiao_nrf52840_sx1262"), "xiao-nrf52840-sx1262")
        self.assertEqual(release.board_name(ROOT, "itsybitsy_nrf52840"), "itsybitsy-nrf52840")

    def test_the_uf2_and_the_image_carry_the_same_application_and_the_record_vouches_for_it(self):
        self.write()
        # The stand-in converter keeps its arguments on the first line, then the image it was given.
        uf2 = (self.out / "kite-0.11.0-feather_nrf52840.uf2").read_bytes().split(b"\n", 1)[1]
        layout = layout_header.layout_of("s140_v6")
        _, body = bridle.read_image((self.out / "kite-0.11.0-feather_nrf52840.image").read_bytes())
        self.assertEqual(uf2[layout["app_origin"] - layout["loader_origin"]:], body)
        record = state_record.encode_record(len(body), 0, 11, "0.11.0", hashlib.sha256(body).digest())
        at = layout["state_origin"] - layout["loader_origin"]
        self.assertEqual(uf2[at:at + len(record)], record)

    def test_the_notes_name_every_file_the_protocol_and_the_version(self):
        self.write(["feather_nrf52840"])
        text = (self.out / "release-notes.md").read_text()
        self.assertIn("`kite-0.11.0-feather_nrf52840.uf2` | `kite-0.11.0-feather_nrf52840.image`", text)
        self.assertIn("Adafruit Feather nRF52840 Express", text)
        self.assertIn("protocol 0.11", text)
        self.assertIn("1 Mbaud", text)
        self.assertIn(f"update loader is version {loader_version.version()}", text)

    def test_a_board_or_loader_that_was_not_built_is_refused_and_nothing_is_written(self):
        with self.assertRaises(FileNotFoundError):
            self.write(["feather_nrf52840", "itsybitsy_nrf52840"])
        self.assertFalse(self.out.exists())
        (self.build / "loader_xiao_nrf52840" / "firmware.hex").unlink()
        with self.assertRaisesRegex(FileNotFoundError, "loader_xiao_nrf52840"):
            self.write()

    def test_a_version_the_header_cannot_hold_is_refused(self):
        with self.assertRaises(ValueError):
            self.write(version="0.11.0-dev.1234+g0123456789abcdef0123456789abcdef.dirty")

    def test_old_files_in_the_output_are_removed(self):
        self.out.mkdir()
        (self.out / "kite-0.5.0-feather_nrf52840.uf2").write_bytes(b"old")
        self.write(["feather_nrf52840"])
        self.assertFalse((self.out / "kite-0.5.0-feather_nrf52840.uf2").exists())


class Version(unittest.TestCase):
    def test_the_tags_own_version_passes(self):
        self.assertIsNone(release.check_version("0.6.0", "v0.6.0"))
        self.assertIsNone(release.check_version("0.6.0", None))

    def test_a_dirty_or_later_build_is_refused(self):
        self.assertIn("0.6.0+dirty", release.check_version("0.6.0+dirty", "v0.6.0"))
        self.assertIsNotNone(release.check_version("0.6.0-dev.2+gabc1234", "v0.6.0"))
        self.assertIsNotNone(release.check_version("0.0.0-dev+gabc1234", "v0.6.0"))

    def test_the_protocol_is_read_from_bridle_version(self):
        self.assertEqual(release.protocol("tag=bridle-v0.6.0\nprotocol=0.6\n"), "0.6")
        self.assertEqual(release.protocol(""), "unknown")


class ReadingBounds(unittest.TestCase):
    def test_placeholder_bounds_refuse_a_release(self):
        self.assertIn("placeholders", release.check_reading_bounds("static constexpr bool BOUNDS_ARE_PLACEHOLDERS = true;"))

    def test_the_specifications_bounds_pass(self):
        self.assertIsNone(release.check_reading_bounds("static constexpr bool BOUNDS_ARE_PLACEHOLDERS = false;"))

    def test_a_header_without_the_flag_is_refused_rather_than_passed(self):
        self.assertIn("cannot tell", release.check_reading_bounds("// nothing here"))

    def test_the_header_in_the_tree_is_accepted(self):
        self.assertIsNone(release.check_reading_bounds(release.DEADLINE_HEADER.read_text()))

    def test_main_refuses_placeholder_bounds_before_it_writes_anything(self):
        with tempfile.TemporaryDirectory() as tmp:
            build, out, header = Path(tmp) / "build", Path(tmp) / "release", Path(tmp) / "reading_deadline.h"
            (build / "feather_nrf52840").mkdir(parents=True)
            (build / "feather_nrf52840" / "firmware.uf2").write_bytes(b"fw")
            header.write_text("static constexpr bool BOUNDS_ARE_PLACEHOLDERS = true;\n")
            with mock.patch.object(release, "DEADLINE_HEADER", header), \
                    mock.patch.object(release.pio_version, "describe", return_value="v0.6.0"), \
                    mock.patch("sys.stderr", new_callable=io.StringIO) as stderr:
                status = release.main(["--out", str(out), "--uf2conv", "unused", "--build-dir", str(build), "--expect-tag", "v0.6.0",
                                       "feather_nrf52840"])
            self.assertEqual(status, 1)
            self.assertIn("placeholders", stderr.getvalue())
            self.assertFalse(out.exists())


class Boards(unittest.TestCase):
    def test_every_board_the_makefile_builds_has_a_description(self):
        line = next(l for l in (ROOT / "Makefile").read_text().splitlines() if l.startswith("BOARDS :="))
        boards = line.split(":=", 1)[1].split()
        self.assertEqual(sorted(boards), sorted(release.BOARDS))

    def test_an_unknown_board_is_a_usage_error(self):
        with self.assertRaises(SystemExit):
            release.main(["--out", "unused", "--uf2conv", "unused", "no_such_board"])


class Workflow(unittest.TestCase):
    def test_the_release_workflow_runs_on_version_tags_and_checks_the_version(self):
        text = (ROOT / ".github" / "workflows" / "release.yml").read_text()
        self.assertTrue(re.search(r"tags:\s*\n\s*- \"v\[0-9\]", text))
        self.assertIn("fetch-depth: 0", text)  # git describe needs the tag
        self.assertIn("RELEASE_TAG=", text)


if __name__ == "__main__":
    unittest.main()
