"""Self-test for scripts/layout_header.py and scripts/pio_layout.py: python3 scripts/layout_header_test.py"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import layout_header  # noqa: E402
import pio_layout  # noqa: E402

ROOT = Path(__file__).parent.parent

HEADER = """
static constexpr uint32_t kS140V6LoaderOrigin = 0x26000;
static constexpr uint32_t kS140V6AppOrigin = 0x2F000;
static constexpr uint32_t kS140V7LoaderOrigin = 0x27000;
static constexpr uint32_t kS140V7AppOrigin = 0x30000;
static constexpr uint32_t kLoaderReserve = 0x8000;
static constexpr uint32_t kStateSize = 0x1000;
static constexpr uint32_t kFlashEnd = 0xED000;
"""


class Reading(unittest.TestCase):
    def test_the_real_header_gives_both_variants(self):
        v6, v7 = layout_header.layout_of("s140_v6"), layout_header.layout_of("s140_v7")
        self.assertEqual((v6["loader_origin"], v6["app_origin"]), (0x26000, 0x2F000))
        self.assertEqual((v7["loader_origin"], v7["app_origin"]), (0x27000, 0x30000))
        self.assertEqual(v7["state_origin"], 0x2F000)

    def test_a_layout_is_read_from_the_constants(self):
        layout = layout_header.layout_of("s140_v6", HEADER)
        self.assertEqual(layout, {"loader_origin": 0x26000, "app_origin": 0x2F000, "loader_size": 0x8000,
                                  "state_size": 0x1000, "flash_end": 0xED000, "state_origin": 0x2E000})

    def test_an_unknown_variant_is_refused(self):
        with self.assertRaisesRegex(ValueError, "unknown SoftDevice variant"):
            layout_header.layout_of("s132_v6", HEADER)

    def test_a_missing_constant_is_named(self):
        with self.assertRaisesRegex(ValueError, "kFlashEnd"):
            layout_header.layout_of("s140_v6", HEADER.replace("kFlashEnd", "kOther"))

    def test_a_gap_before_the_application_is_refused(self):
        with self.assertRaisesRegex(ValueError, "right behind the state page"):
            layout_header.layout_of("s140_v6", HEADER.replace("0x2F000", "0x30000"))

    def test_an_area_off_a_page_is_refused(self):
        with self.assertRaisesRegex(ValueError, "not a multiple"):
            layout_header.layout_of("s140_v6", HEADER.replace("0x26000", "0x26004").replace("0x2F000", "0x2F004"))

    def test_an_empty_application_area_is_refused(self):
        with self.assertRaisesRegex(ValueError, "empty"):
            layout_header.layout_of("s140_v6", HEADER.replace("0xED000", "0x2F000"))


class Environments(unittest.TestCase):
    INI = "[env:a]\nboard = x\ncustom_softdevice = s140_v6\n\n[env:b]\nboard = y\n"

    def test_the_variant_of_an_environment_is_read(self):
        self.assertEqual(layout_header.softdevice_of(self.INI, "a"), "s140_v6")

    def test_an_environment_without_a_variant_is_refused(self):
        with self.assertRaisesRegex(ValueError, "no custom_softdevice"):
            layout_header.softdevice_of(self.INI, "b")

    def test_an_unknown_environment_is_refused(self):
        with self.assertRaisesRegex(ValueError, "no environment"):
            layout_header.softdevice_of(self.INI, "c")

    def test_every_board_and_loader_environment_of_platformio_ini_names_a_variant(self):
        ini = (ROOT / "platformio.ini").read_text()
        for board in ("itsybitsy_nrf52840", "xiao_nrf52840", "xiao_nrf52840_sx1262", "feather_nrf52840"):
            self.assertEqual(layout_header.softdevice_of(ini, board), layout_header.softdevice_of(ini, f"loader_{board}"))
            self.assertIn(layout_header.softdevice_of(ini, board), layout_header.VARIANTS)

    def test_the_itsybitsy_and_the_feather_have_the_older_softdevice_and_the_xiao_boards_the_newer(self):
        ini = (ROOT / "platformio.ini").read_text()
        self.assertEqual(layout_header.softdevice_of(ini, "itsybitsy_nrf52840"), "s140_v6")
        self.assertEqual(layout_header.softdevice_of(ini, "feather_nrf52840"), "s140_v6")
        self.assertEqual(layout_header.softdevice_of(ini, "xiao_nrf52840"), "s140_v7")
        self.assertEqual(layout_header.softdevice_of(ini, "xiao_nrf52840_sx1262"), "s140_v7")


class BuildSettings(unittest.TestCase):
    def test_the_application_gets_the_symbols_the_variant_define_and_the_loader_marker(self):
        defines, link = pio_layout.build_settings("s140_v7", is_loader=False)
        self.assertEqual(defines, ["KITE_S140_V7", "KITE_BEHIND_LOADER"])
        self.assertEqual(link, ["-Wl,--defsym=KITE_LOADER_ORIGIN=0x27000", "-Wl,--defsym=KITE_LOADER_SIZE=0x8000",
                                "-Wl,--defsym=KITE_APP_ORIGIN=0x30000", "-Wl,--defsym=KITE_FLASH_END=0xed000"])

    def test_the_loader_does_not_claim_to_run_behind_a_loader(self):
        defines, _ = pio_layout.build_settings("s140_v6", is_loader=True)
        self.assertEqual(defines, ["KITE_S140_V6"])


if __name__ == "__main__":
    unittest.main()
