"""Self-test for scripts/upload_uf2.sh: python3 scripts/upload_uf2_test.py

A directory with an INFO_UF2.TXT stands in for the bootloader's drive; the test removes the file the way the
bootloader's drive goes away once it has taken the image.
"""

import os
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

SCRIPT = Path(__file__).parent / "upload_uf2.sh"


class UploadUf2(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.tmp = Path(self.dir.name)
        self.uf2 = self.tmp / "kite.uf2"
        self.uf2.write_bytes(b"uf2")
        self.drive = self.tmp / "drive"
        self.drive.mkdir()

    def start(self, wait_s="5"):
        env = {**os.environ, "KITE_DRIVE_WAIT_S": wait_s}
        return subprocess.Popen(["bash", str(SCRIPT), str(self.uf2), str(self.drive)], env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, text=True)

    def test_the_file_is_copied_and_the_script_ends_when_the_drive_goes_away(self):
        (self.drive / "INFO_UF2.TXT").write_text("UF2 Bootloader")
        process = self.start()
        for _ in range(100):
            if (self.drive / "kite.uf2").exists():
                break
            time.sleep(0.05)
        self.assertEqual((self.drive / "kite.uf2").read_bytes(), b"uf2")
        self.assertIsNone(process.poll(), "the board has not restarted yet")
        (self.drive / "INFO_UF2.TXT").unlink()
        out, _ = process.communicate(timeout=5)
        self.assertEqual(process.returncode, 0)
        self.assertIn("restarted", out)

    def test_a_drive_that_is_not_a_bootloader_gets_nothing(self):
        process = self.start()
        _, err = process.communicate(timeout=5)
        self.assertNotEqual(process.returncode, 0)
        self.assertIn("not a UF2 bootloader drive", err)
        self.assertFalse((self.drive / "kite.uf2").exists())

    def test_a_board_that_does_not_restart_is_reported_after_the_bound(self):
        (self.drive / "INFO_UF2.TXT").write_text("UF2 Bootloader")
        _, err = self.start(wait_s="1").communicate(timeout=10)
        self.assertIn("did not restart", err)

    def test_a_missing_uf2_is_reported(self):
        self.uf2.unlink()
        (self.drive / "INFO_UF2.TXT").write_text("UF2 Bootloader")
        _, err = self.start().communicate(timeout=5)
        self.assertIn("does not exist", err)


if __name__ == "__main__":
    unittest.main()
