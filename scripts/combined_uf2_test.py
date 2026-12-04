"""Self-test for scripts/uf2_tools.py and scripts/combined_uf2.py: build/tools/venv/bin/python scripts/combined_uf2_test.py"""

import hashlib
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import combined_uf2  # noqa: E402
import layout_header  # noqa: E402
import state_record  # noqa: E402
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


LAYOUT = layout_header.layout_of("s140_v7")  # loader 0x27000 (32 KB), state page 0x2F000, application 0x30000


class LayoutChecks(unittest.TestCase):
    def test_images_in_their_places_pass(self):
        combined_uf2.check_images(LAYOUT, (0x27000, 0x27100), (0x30000, 0x50000))

    def test_a_loader_past_its_reserve_is_refused(self):
        with self.assertRaisesRegex(ValueError, "past its reserve"):
            combined_uf2.check_images(LAYOUT, (0x27000, 0x2F001), (0x30000, 0x50000))

    def test_a_loader_at_the_wrong_start_is_refused(self):
        with self.assertRaisesRegex(ValueError, "loader starts"):
            combined_uf2.check_images(LAYOUT, (0x26000, 0x26100), (0x30000, 0x50000))

    def test_an_application_at_the_wrong_start_is_refused(self):
        with self.assertRaisesRegex(ValueError, "application starts"):
            combined_uf2.check_images(LAYOUT, (0x27000, 0x27100), (0x27000 + 0x100, 0x50000))

    def test_an_application_into_the_bootloader_is_refused(self):
        with self.assertRaisesRegex(ValueError, "past the flash"):
            combined_uf2.check_images(LAYOUT, (0x27000, 0x27100), (0x30000, 0xED001))


class Protocol(unittest.TestCase):
    def test_the_protocol_is_the_one_bridle_version_names(self):
        self.assertEqual(combined_uf2.protocol_of("bridle=0.11.0\nprotocol=0.11\n"), (0, 11))

    def test_a_file_without_a_protocol_line_is_refused(self):
        with self.assertRaisesRegex(ValueError, "no protocol"):
            combined_uf2.protocol_of("bridle=0.11.0\n")


class Version(unittest.TestCase):
    def test_the_version_is_the_defined_one_without_the_quoting(self):
        self.assertEqual(combined_uf2.firmware_version([("X", 1), ("KITE_FW_VERSION", '\\"0.10.0\\"')]), "0.10.0")

    def test_a_build_without_a_version_is_refused(self):
        with self.assertRaisesRegex(ValueError, "no KITE_FW_VERSION"):
            combined_uf2.firmware_version(["KITE_S140_V7"])


class CombinedUf2(unittest.TestCase):
    @staticmethod
    def converter(tmp):
        """A stand-in for the Adafruit core's converter: it copies the bin it was given and the arguments to its output."""
        conv = tmp / "uf2conv.py"
        conv.write_text("import sys\nargs = sys.argv\nout = args[args.index('-o') + 1]\n"
                        "open(out, 'wb').write(' '.join(args[2:]).encode() + b'\\n' + open(args[1], 'rb').read())\n")
        return conv

    def build(self, tmp):
        write_hex(tmp / "l.hex", 0x27000, b"\x00" * 64)
        write_hex(tmp / "a.hex", 0x30000, b"\x11" * 64)
        text = combined_uf2.build(LAYOUT, tmp / "l.hex", tmp / "a.hex", "0.11.0-dev", (0, 11), self.converter(tmp),
                                  tmp / "out" / "s.uf2")
        arguments, image = (tmp / "out" / "s.uf2").read_bytes().split(b"\n", 1)
        return text, arguments.decode(), image

    def test_the_uf2_covers_both_images_and_the_gap_under_the_nrf52840_family_id(self):
        with tempfile.TemporaryDirectory() as tmp:
            text, arguments, image = self.build(Path(tmp))
            self.assertIn(f"-b {0x27000:#x}", arguments)
            self.assertIn(f"-f {uf2_tools.NRF52840_FAMILY_ID}", arguments)
            self.assertEqual(len(image), 0x30000 + 64 - 0x27000)
            self.assertIn("application  0x030000", text)

    def test_the_state_page_holds_the_record_of_the_application(self):
        with tempfile.TemporaryDirectory() as tmp:
            _, _, image = self.build(Path(tmp))
            at = LAYOUT["state_origin"] - 0x27000
            expected = state_record.encode_record(64, 0, 11, "0.11.0-dev", hashlib.sha256(b"\x11" * 64).digest())
            self.assertEqual(image[at:at + len(expected)], expected)
            self.assertEqual(image[at + len(expected):LAYOUT["app_origin"] - 0x27000],
                             b"\xFF" * (LAYOUT["app_origin"] - LAYOUT["state_origin"] - len(expected)))

    def test_the_rest_of_the_loaders_reserve_is_erased_and_the_images_are_in_place(self):
        with tempfile.TemporaryDirectory() as tmp:
            _, _, image = self.build(Path(tmp))
            self.assertEqual(image[:64], b"\x00" * 64)
            self.assertEqual(set(image[64:LAYOUT["state_origin"] - 0x27000]), {0xFF})
            self.assertEqual(image[LAYOUT["app_origin"] - 0x27000:], b"\x11" * 64)


class RealConverter(unittest.TestCase):
    CONVERTER = Path.home() / ".platformio/packages/framework-arduinoadafruitnrf52/tools/uf2conv/uf2conv.py"

    @unittest.skipUnless(CONVERTER.is_file(), "the Adafruit core is not installed")
    def test_every_block_of_the_real_converter_carries_the_family_id_and_a_target_address(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            write_hex(tmp / "l.hex", 0x27000, b"\x00" * 300)
            write_hex(tmp / "a.hex", 0x30000, b"\x11" * 300)
            combined_uf2.build(LAYOUT, tmp / "l.hex", tmp / "a.hex", "0.11.0-dev", (0, 11), self.CONVERTER,
                               tmp / "s.uf2")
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
