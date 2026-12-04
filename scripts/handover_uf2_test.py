"""Self-test for scripts/uf2_tools.py and scripts/handover_uf2.py: python3 scripts/handover_uf2_test.py"""

import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import handover_uf2  # noqa: E402
import uf2_tools  # noqa: E402

ROOT = Path(__file__).parent.parent
UF2_MAGIC_START0 = 0x0A324655


def hex_line(kind, address, data=b""):
    body = bytes([len(data), address >> 8, address & 0xFF, kind]) + data
    return ":" + (body + bytes([(-sum(body)) & 0xFF])).hex().upper()


def write_hex(path, address, data):
    """An Intel HEX file with @p data at @p address (extended linear address records, 16-byte data records)."""
    lines = [hex_line(4, 0, (address >> 16).to_bytes(2, "big"))]
    for i in range(0, len(data), 16):
        lines.append(hex_line(0, (address + i) & 0xFFFF, data[i:i + 16]))
    lines.append(hex_line(1, 0))
    path.write_text("\n".join(lines) + "\n")


class HexReading(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_the_lowest_address_follows_the_extended_address_record(self):
        write_hex(self.dir / "a.hex", 0x27000, b"\x01\x02\x03\x04")
        self.assertEqual(uf2_tools.lowest_address(self.dir / "a.hex"), 0x27000)

    def test_a_hex_without_data_is_refused(self):
        (self.dir / "e.hex").write_text(hex_line(1, 0) + "\n")
        with self.assertRaises(ValueError):
            uf2_tools.lowest_address(self.dir / "e.hex")

    def test_two_images_merge_with_erased_flash_between_them(self):
        write_hex(self.dir / "l.hex", 0x27000, b"\xAA\xBB")
        write_hex(self.dir / "a.hex", 0x27008, b"\xCC")
        base, image = uf2_tools.merged_image([self.dir / "l.hex", self.dir / "a.hex"])
        self.assertEqual((base, image), (0x27000, b"\xAA\xBB" + b"\xFF" * 6 + b"\xCC"))

    def test_two_images_on_one_address_are_refused(self):
        write_hex(self.dir / "l.hex", 0x27000, b"\xAA\xBB")
        write_hex(self.dir / "a.hex", 0x27001, b"\xCC")
        with self.assertRaises(ValueError):
            uf2_tools.merged_image([self.dir / "l.hex", self.dir / "a.hex"])


class LayoutChecks(unittest.TestCase):
    LAYOUT = {"KITE_LOADER_ORIGIN": 0x27000, "KITE_LOADER_SIZE": 0x8000, "KITE_STATE_SIZE": 0x1000,
              "KITE_APP_ORIGIN": 0x30000}

    def test_the_layout_is_read_from_the_handover_section_of_platformio_ini(self):
        layout = handover_uf2.read_layout((ROOT / "platformio.ini").read_text())
        self.assertEqual(layout["KITE_APP_ORIGIN"], layout["KITE_LOADER_ORIGIN"] + layout["KITE_LOADER_SIZE"]
                         + layout["KITE_STATE_SIZE"])

    def test_a_missing_number_is_named(self):
        with self.assertRaisesRegex(ValueError, "KITE_APP_ORIGIN"):
            handover_uf2.read_layout("[handover]\nlayout_flags =\n  -DKITE_LOADER_ORIGIN=0x27000\n  -DKITE_LOADER_SIZE=0x8000\n"
                                  "  -DKITE_STATE_SIZE=0x1000\n[env]\n")

    def test_a_file_without_the_section_is_refused(self):
        with self.assertRaisesRegex(ValueError, "no .handover. section"):
            handover_uf2.read_layout("[env]\n")

    def test_images_in_their_places_pass(self):
        handover_uf2.check_images(self.LAYOUT, (0x27000, 0x27100), (0x30000, 0x50000))

    def test_a_loader_past_its_reserve_is_refused(self):
        with self.assertRaisesRegex(ValueError, "past its reserve"):
            handover_uf2.check_images(self.LAYOUT, (0x27000, 0x2F001), (0x30000, 0x50000))

    def test_a_loader_at_the_wrong_start_is_refused(self):
        with self.assertRaisesRegex(ValueError, "loader starts"):
            handover_uf2.check_images(self.LAYOUT, (0x26000, 0x26100), (0x30000, 0x50000))

    def test_an_application_at_the_wrong_start_is_refused(self):
        with self.assertRaisesRegex(ValueError, "application starts"):
            handover_uf2.check_images(self.LAYOUT, (0x27000, 0x27100), (0x27000 + 0x100, 0x50000))


class CombinedUf2(unittest.TestCase):
    def test_the_uf2_covers_both_images_and_the_gap_under_the_nrf52840_family_id(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            conv = tmp / "uf2conv.py"
            # A stand-in for the Adafruit core's converter: it records its arguments next to the bin it was given.
            conv.write_text("import sys, shutil\nargs = sys.argv\nout = args[args.index('-o') + 1]\n"
                            "open(out, 'w').write(' '.join(args[2:]) + ' ' + str(len(open(args[1], 'rb').read())))\n")
            write_hex(tmp / "l.hex", 0x27000, b"\x00" * 64)
            write_hex(tmp / "a.hex", 0x30000, b"\x11" * 64)
            layout = {"KITE_LOADER_ORIGIN": 0x27000, "KITE_LOADER_SIZE": 0x8000, "KITE_STATE_SIZE": 0x1000,
                      "KITE_APP_ORIGIN": 0x30000}
            text = handover_uf2.build(layout, tmp / "l.hex", tmp / "a.hex", conv, tmp / "out" / "s.uf2")
            record = (tmp / "out" / "s.uf2").read_text()
            self.assertIn(f"-b {0x27000:#x}", record)
            self.assertIn(f"-f {uf2_tools.NRF52840_FAMILY_ID}", record)
            self.assertTrue(record.endswith(str(0x30000 + 64 - 0x27000)), record)
            self.assertIn("application  0x030000", text)


class RealConverter(unittest.TestCase):
    CONVERTER = Path.home() / ".platformio/packages/framework-arduinoadafruitnrf52/tools/uf2conv/uf2conv.py"

    @unittest.skipUnless(CONVERTER.is_file(), "the Adafruit core is not installed")
    def test_every_block_of_the_real_converter_carries_the_family_id_and_a_target_address(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            write_hex(tmp / "l.hex", 0x27000, b"\x00" * 300)
            write_hex(tmp / "a.hex", 0x30000, b"\x11" * 300)
            layout = {"KITE_LOADER_ORIGIN": 0x27000, "KITE_LOADER_SIZE": 0x8000, "KITE_STATE_SIZE": 0x1000,
                      "KITE_APP_ORIGIN": 0x30000}
            handover_uf2.build(layout, tmp / "l.hex", tmp / "a.hex", self.CONVERTER, tmp / "s.uf2")
            data = (tmp / "s.uf2").read_bytes()
            self.assertEqual(len(data) % 512, 0)
            blocks = [struct.unpack_from("<8I", data, i) for i in range(0, len(data), 512)]
            self.assertTrue(all(b[0] == UF2_MAGIC_START0 for b in blocks))
            self.assertTrue(all(b[7] == 0xADA52840 for b in blocks))
            self.assertEqual(blocks[0][3], 0x27000)
            # uf2conv pads the last block with erased bytes to a whole 256-byte payload.
            self.assertGreaterEqual(blocks[-1][3] + blocks[-1][4], 0x30000 + 300)
            self.assertLess(blocks[-1][3], 0x30000 + 300)


if __name__ == "__main__":
    unittest.main()
