"""Self-test for scripts/release_files.py: python3 scripts/release_files_test.py"""

import hashlib
import io
import re
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).parent))
import release_files as release  # noqa: E402

ROOT = Path(__file__).parent.parent


class ReleaseFiles(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.build = Path(self.tmp.name) / "build"
        self.out = Path(self.tmp.name) / "release"
        for board in ("feather_nrf52840", "xiao_nrf52840"):
            (self.build / board).mkdir(parents=True)
            (self.build / board / "firmware.uf2").write_bytes(board.encode())

    def tearDown(self):
        self.tmp.cleanup()

    def test_each_board_gets_its_named_file_and_its_hash(self):
        written = release.write_release("0.6.0", ["feather_nrf52840", "xiao_nrf52840"], self.build, self.out, "0.6")
        self.assertEqual([p.name for p in written], ["kite-0.6.0-feather_nrf52840.uf2", "kite-0.6.0-xiao_nrf52840.uf2"])
        self.assertEqual(written[0].read_bytes(), b"feather_nrf52840")
        sums = (self.out / "SHA256SUMS").read_text().splitlines()
        self.assertEqual(sums[0], f"{hashlib.sha256(b'feather_nrf52840').hexdigest()}  kite-0.6.0-feather_nrf52840.uf2")
        self.assertEqual(len(sums), 2)

    def test_the_notes_name_every_file_the_protocol_and_the_version(self):
        release.write_release("0.6.0", ["feather_nrf52840"], self.build, self.out, "0.6")
        text = (self.out / "release-notes.md").read_text()
        self.assertIn("`kite-0.6.0-feather_nrf52840.uf2` | Adafruit Feather nRF52840 Express", text)
        self.assertIn("protocol 0.6", text)
        self.assertIn("1 Mbaud", text)

    def test_a_board_that_was_not_built_is_refused_and_nothing_is_written(self):
        with self.assertRaises(FileNotFoundError):
            release.write_release("0.6.0", ["feather_nrf52840", "itsybitsy_nrf52840"], self.build, self.out, "0.6")
        self.assertFalse(self.out.exists())

    def test_old_files_in_the_output_are_removed(self):
        self.out.mkdir()
        (self.out / "kite-0.5.0-feather_nrf52840.uf2").write_bytes(b"old")
        release.write_release("0.6.0", ["feather_nrf52840"], self.build, self.out, "0.6")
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
                status = release.main(["--out", str(out), "--build-dir", str(build), "--expect-tag", "v0.6.0",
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
            release.main(["--out", "unused", "no_such_board"])


class Workflow(unittest.TestCase):
    def test_the_release_workflow_runs_on_version_tags_and_checks_the_version(self):
        text = (ROOT / ".github" / "workflows" / "release.yml").read_text()
        self.assertTrue(re.search(r"tags:\s*\n\s*- \"v\[0-9\]", text))
        self.assertIn("fetch-depth: 0", text)  # git describe needs the tag
        self.assertIn("RELEASE_TAG=", text)


if __name__ == "__main__":
    unittest.main()
