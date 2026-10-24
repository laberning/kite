#!/usr/bin/env python3
"""Tests for fuzz_seeds.py: the seed files are well-formed scripts of the harness, and the gfsk_raw scripts
reach the radio the way the scenarios do. Run via `make script-test`."""

import tempfile
import unittest
from pathlib import Path

import fuzz_seeds

OP_COMMAND, OP_AIR, OP_TIME = fuzz_seeds.OP_COMMAND, fuzz_seeds.OP_AIR, fuzz_seeds.OP_TIME


def records(seed: bytes) -> list[tuple[int, bytes]]:
    """The (op, payload) records of a seed, failing on a record that runs past the end."""
    out, pos = [], 0
    while pos < len(seed):
        op, length = seed[pos], seed[pos + 1]
        assert pos + 2 + length <= len(seed), "a record runs past the end of its seed"
        out.append((op, seed[pos + 2:pos + 2 + length]))
        pos += 2 + length
    return out


class GfskScripts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            fuzz_seeds.sys.argv = ["fuzz_seeds.py", str(out), "dispatcher"]
            assert fuzz_seeds.main() == 0
            cls.seeds = {p.name: p.read_bytes() for p in out.iterdir()}

    def test_every_vector_still_has_a_seed_and_the_gfsk_scripts_come_on_top(self):
        self.assertIn("hello", self.seeds)
        self.assertEqual({n for n in self.seeds if n.startswith("gfsk_")},
                         {"gfsk_listen_and_receive", "gfsk_preamble_without_sync", "gfsk_scan", "gfsk_tx_long_preamble"})

    def test_every_seed_is_a_whole_number_of_records(self):
        for name, seed in self.seeds.items():
            with self.subTest(name):
                records(seed)

    def test_a_listen_script_sets_up_radio_1_then_receives_a_gfsk_frame(self):
        ops = records(self.seeds["gfsk_listen_and_receive"])
        self.assertEqual([op for op, _ in ops], [OP_COMMAND, OP_COMMAND, OP_AIR, OP_TIME])
        self.assertEqual(ops[1][1][:2], bytes([fuzz_seeds.bridle.MSG_TYPE["rx_on"], fuzz_seeds.GFSK_RADIO]))
        air = ops[2][1]
        self.assertTrue(air[0] & fuzz_seeds.AIR_GFSK_FLAG)
        self.assertEqual((air[0] & 3, air[3]), (1, 1))  # 868.95 MHz, with a sync word
        self.assertEqual(len(air) - 4, 48)

    def test_the_preamble_only_script_has_no_sync_word_and_no_payload(self):
        air = [p for op, p in records(self.seeds["gfsk_preamble_without_sync"]) if op == OP_AIR][0]
        self.assertEqual((air[3], len(air) - 4), (0, 0))

    def test_the_scan_script_sends_a_long_preamble_on_two_channels(self):
        airs = [p for op, p in records(self.seeds["gfsk_scan"]) if op == OP_AIR]
        self.assertEqual([a[0] & 3 for a in airs], [0, 2])
        self.assertTrue(all(a[2] == 255 for a in airs))  # 1021 bytes of preamble

    def test_a_host_vector_seed_is_its_command_without_seq_and_crc(self):
        (op, payload), = records(self.seeds["tx_io868_long_preamble"])
        self.assertEqual(op, OP_COMMAND)
        self.assertEqual(payload[0], fuzz_seeds.bridle.MSG_TYPE["tx"])


if __name__ == "__main__":
    unittest.main()
