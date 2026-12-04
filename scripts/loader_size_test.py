"""Self-test for scripts/loader_size.py: python3 scripts/loader_size_test.py"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import loader_size  # noqa: E402


class Rule(unittest.TestCase):
    def test_a_loader_of_at_most_16_kb_keeps_32_kb(self):
        self.assertEqual(loader_size.rule_reserve(1), 32768)
        self.assertEqual(loader_size.rule_reserve(6300), 32768)
        self.assertEqual(loader_size.rule_reserve(16384), 32768)

    def test_a_larger_loader_gets_the_4_kb_step_that_leaves_twice_its_size(self):
        self.assertEqual(loader_size.rule_reserve(16385), 36864)  # twice is 32770: the next step is 36864
        self.assertEqual(loader_size.rule_reserve(20000), 40960)  # twice is 40000
        self.assertEqual(loader_size.rule_reserve(20480), 40960)  # twice is exactly 40960

    def test_every_answer_leaves_at_least_twice_the_size(self):
        for size in range(1, 70000, 97):
            self.assertGreaterEqual(loader_size.rule_reserve(size), 2 * size)


class Report(unittest.TestCase):
    def test_loaders_within_half_the_reserve_pass(self):
        text, ok = loader_size.report({"a": 6288, "b": 16384}, 32768)
        self.assertTrue(ok)
        self.assertIn("within half", text)

    def test_a_loader_over_half_the_reserve_fails_and_says_what_the_rule_gives(self):
        text, ok = loader_size.report({"a": 6288, "b": 16385}, 32768)
        self.assertFalse(ok)
        self.assertIn("OVER", text)
        self.assertIn("rule gives 36864", text)

    def test_the_real_reserve_is_the_one_of_the_layout_header(self):
        import layout_header
        self.assertEqual(layout_header.layout_of("s140_v7")["loader_size"], 32768)


if __name__ == "__main__":
    unittest.main()
