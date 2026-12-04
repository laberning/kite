"""Self-test for scripts/state_record.py: build/tools/venv/bin/python scripts/state_record_test.py"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import state_record  # noqa: E402

ROOT = Path(__file__).parent.parent
#: The same bytes as kGoldenHex in tests/loader/state_record_test.cpp: the loader and this tool agree on the format.
GOLDEN = ("4b4c445201000000cd810100000b0e00a0a1a2a3a4a5a6a7a8a9aaabacadaeafb0b1b2b3b4b5b6b7b8b9babbbcbdbebf"
          "76302e31312e302d332d67616263000000000000000000000000000000000000cd5300000d60dec0")


class Record(unittest.TestCase):
    def test_the_record_is_the_one_the_loader_reads(self):
        record = state_record.encode_record(98765, 0, 11, "v0.11.0-3-gabc", bytes(0xA0 + i for i in range(32)))
        self.assertEqual(record.hex(), GOLDEN)

    def test_the_golden_bytes_are_the_ones_of_the_cpp_test(self):
        text = (ROOT / "tests" / "loader" / "state_record_test.cpp").read_text()
        joined = "".join(part for part in __import__("re").findall(r'"([0-9a-f]+)"', text) if len(part) > 60)
        self.assertEqual(joined, GOLDEN)

    def test_a_record_ends_with_the_commit_word_and_has_the_loaders_size(self):
        record = state_record.encode_record(1, 0, 11, "x", bytes(32))
        self.assertEqual(len(record), state_record.RECORD_BYTES)
        self.assertEqual(record[-4:], (state_record.COMMIT).to_bytes(4, "little"))

    def test_the_checksum_is_the_codecs(self):
        try:
            from bridle.bridle import crc16_kermit
        except ImportError:
            self.skipTest("the Bridle wheel is not installed")
        for data in (b"", b"123456789", bytes(range(80))):
            self.assertEqual(state_record.crc16_kermit(data), crc16_kermit(data))

    def test_a_version_over_32_bytes_is_refused(self):
        with self.assertRaisesRegex(ValueError, "keeps 32"):
            state_record.encode_record(1, 0, 11, "v" * 33, bytes(32))

    def test_a_hash_of_the_wrong_length_is_refused(self):
        with self.assertRaisesRegex(ValueError, "32 bytes"):
            state_record.encode_record(1, 0, 11, "x", bytes(31))


if __name__ == "__main__":
    unittest.main()
