"""Self-test for scripts/pio_version.py: python3 scripts/pio_version_test.py"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from pio_version import version_from_describe  # noqa: E402


class VersionFromDescribe(unittest.TestCase):
    def test_a_tag_is_its_version(self):
        self.assertEqual(version_from_describe("v0.1.0\n"), "0.1.0")

    def test_a_dirty_tag_says_so(self):
        self.assertEqual(version_from_describe("v1.2.3-dirty"), "1.2.3+dirty")

    def test_commits_after_a_tag_are_a_dev_build_of_it(self):
        self.assertEqual(version_from_describe("v0.1.0-4-g3524537"), "0.1.0-dev.4+g3524537")

    def test_no_tag_is_dev_zero(self):
        self.assertEqual(version_from_describe("3524537"), "0.0.0-dev+g3524537")

    def test_no_tag_dirty(self):
        self.assertEqual(version_from_describe("3524537-dirty"), "0.0.0-dev+g3524537.dirty")

    def test_commits_after_a_tag_dirty(self):
        self.assertEqual(version_from_describe("v0.1.0-4-g3524537-dirty"), "0.1.0-dev.4+g3524537.dirty")

    def test_outside_git_is_unknown(self):
        self.assertEqual(version_from_describe(""), "0.0.0-dev+unknown")

    def test_unrecognised_output_is_unknown(self):
        self.assertEqual(version_from_describe("fatal: not a git repository"), "0.0.0-dev+unknown")


if __name__ == "__main__":
    unittest.main()
