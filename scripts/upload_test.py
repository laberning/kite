"""Self-test for scripts/upload.sh: python3 scripts/upload_test.py

A fake PlatformIO wrapper (KITE_PIO) stands in for the real one: it prints what the test tells it to,
counts its calls, and shows the upload port it was given.
"""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

UPLOAD = Path(__file__).parent / "upload.sh"


class Upload(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.calls = Path(self.dir.name) / "calls"

    def fake_pio(self, outcomes):
        """A wrapper whose n-th call prints outcomes[n] (the last repeats), and records the upload port."""
        script = Path(self.dir.name) / "pio.sh"
        script.write_text("#!/usr/bin/env bash\n"
                          f'echo "$PLATFORMIO_UPLOAD_PORT" >> {self.calls}\n'
                          f'n=$(wc -l < {self.calls})\n'
                          'case "$n" in\n' +
                          "".join(f'  {i + 1}) echo "{out}";;\n' for i, out in enumerate(outcomes)) +
                          f'  *) echo "{outcomes[-1]}";;\nesac\n')
        script.chmod(0o755)
        return script

    def run_upload(self, outcomes, tries=None, port=None):
        env = {**os.environ, "KITE_PIO": str(self.fake_pio(outcomes))}
        env.pop("PLATFORMIO_UPLOAD_PORT", None)
        if port:
            env["PLATFORMIO_UPLOAD_PORT"] = port
        args = ["bash", str(UPLOAD), "env"] + ([str(tries)] if tries else [])
        return subprocess.run(args, env=env, capture_output=True, text=True, check=False)

    def attempts(self):
        return len(self.calls.read_text().splitlines())

    def test_a_programmed_device_ends_it_at_once(self):
        result = self.run_upload(["Device programmed."])
        self.assertEqual(result.returncode, 0)
        self.assertEqual(self.attempts(), 1)

    def test_a_failed_attempt_is_repeated_until_it_works(self):
        result = self.run_upload(["SUCCESS but no data received", "Device programmed."])
        self.assertEqual(result.returncode, 0)
        self.assertEqual(self.attempts(), 2)

    def test_success_in_the_tools_words_is_not_taken_for_programming(self):
        result = self.run_upload(["SUCCESS"], tries=2)  # PlatformIO says SUCCESS whatever the DFU tool did
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.attempts(), 2)
        self.assertIn("giving up", result.stderr)

    def test_the_port_is_resolved_so_a_retry_still_finds_it(self):
        node = Path(self.dir.name) / "ttyACM9"
        node.touch()
        link = Path(self.dir.name) / "by-id-link"
        link.symlink_to(node)
        self.run_upload(["Device programmed."], port=str(link))
        self.assertEqual(self.calls.read_text().strip(), str(node.resolve()))


if __name__ == "__main__":
    unittest.main()
