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

    def fake_pio(self, outcomes, extra=""):
        """A wrapper whose n-th call prints outcomes[n] (the last repeats), records the upload port, and then runs
        `extra` (shell)."""
        script = Path(self.dir.name) / "pio.sh"
        script.write_text("#!/usr/bin/env bash\n"
                          f'echo "$PLATFORMIO_UPLOAD_PORT" >> {self.calls}\n'
                          f'n=$(wc -l < {self.calls})\n'
                          f"{extra}\n"
                          'case "$n" in\n' +
                          "".join(f'  {i + 1}) echo "{out}";;\n' for i, out in enumerate(outcomes)) +
                          f'  *) echo "{outcomes[-1]}";;\nesac\n')
        script.chmod(0o755)
        return script

    def run_upload(self, outcomes, tries=None, port=None, by_id=None, extra_pio=""):
        env = {**os.environ, "KITE_PIO": str(self.fake_pio(outcomes, extra_pio))}
        env.pop("PLATFORMIO_UPLOAD_PORT", None)
        if by_id is not None:
            env["KITE_BY_ID_DIR"] = str(by_id)
            env["KITE_PORT_WAIT_S"] = "1"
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

    def test_a_board_named_by_id_is_followed_by_its_serial_number_when_its_name_and_node_change(self):
        by_id = Path(self.dir.name) / "by-id"
        by_id.mkdir()
        app_node, boot_node = Path(self.dir.name) / "ttyACM0", Path(self.dir.name) / "ttyACM1"
        app_node.touch()
        boot_node.touch()
        app_link = by_id / "usb-Adafruit_ItsyBitsy_nRF52840_Express_D9A0190E1EBF056B-if00"
        app_link.symlink_to(app_node)
        boot_link = by_id / "usb-Adafruit_Industries_ItsyBitsy_nRF52840_Express_D9A0190E1EBF056B-if00"
        # The first attempt leaves the board in its bootloader: another name, another node.
        move = f'[ "$n" = 1 ] && rm {app_link} && ln -s {boot_node} {boot_link}'
        result = self.run_upload(["Timed out", "Device programmed."], port=str(app_link), by_id=by_id, extra_pio=move)
        self.assertEqual(result.returncode, 0)
        self.assertEqual(self.calls.read_text().split(), [str(app_node.resolve()), str(boot_node.resolve())])

    def test_a_board_that_does_not_come_back_is_reported_by_its_serial_number(self):
        by_id = Path(self.dir.name) / "by-id"
        by_id.mkdir()
        link = by_id / "usb-Seeed_Studio_XIAO_nRF52840_47ADEBCCA11562D3-if00"
        link.symlink_to(Path(self.dir.name) / "gone")  # a link whose device is not there
        result = self.run_upload(["Device programmed."], tries=1, port=str(link), by_id=by_id)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("serial number 47ADEBCCA11562D3", result.stderr)
        self.assertFalse(self.calls.exists(), "no attempt without a port")


if __name__ == "__main__":
    unittest.main()
