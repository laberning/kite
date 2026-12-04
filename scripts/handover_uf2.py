"""Feasibility scaffolding: one UF2 that holds the loader and the application linked behind it.

    python3 scripts/handover_uf2.py --uf2conv FILE --out FILE LOADER.hex APPLICATION.hex

`make handover-uf2` builds the two images and runs this. The flash layout (where the loader starts, how much it reserves,
where the application starts) is read from `platformio.ini` `[handover]`, the one place it is written down; the images are
checked against it before anything is written. The gap between the loader and the application (the rest of the loader's
reserve and the state page) is part of the UF2 as erased flash, so installing it also erases a state page that an earlier
firmware may have left data in.
"""

import argparse
import re
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import uf2_tools  # noqa: E402

ROOT = Path(__file__).parent.parent
LAYOUT_KEYS = ("KITE_LOADER_ORIGIN", "KITE_LOADER_SIZE", "KITE_STATE_SIZE", "KITE_APP_ORIGIN")


def read_layout(ini_text):
    """The `-DKITE_*` numbers of platformio.ini's `[handover]` section as a dict. Raises ValueError when one is missing."""
    section = re.search(r"^\[handover\]\n(.*?)(?=^\[|\Z)", ini_text, re.MULTILINE | re.DOTALL)
    if section is None:
        raise ValueError("platformio.ini has no [handover] section")
    layout = {key: int(value, 0) for key, value in re.findall(r"-D(KITE_\w+)=(0x[0-9A-Fa-f]+|\d+)", section.group(1))}
    missing = [key for key in LAYOUT_KEYS if key not in layout]
    if missing:
        raise ValueError(f"[handover] does not define {', '.join(missing)}")
    return layout


def check_images(layout, loader_range, app_range):
    """Raise ValueError unless the loader lies inside its reserve and the application starts at its origin.

    Each range is `(first byte, one past the last byte)` of an image."""
    loader_first, loader_end = loader_range
    app_first, _ = app_range
    reserve_end = layout["KITE_LOADER_ORIGIN"] + layout["KITE_LOADER_SIZE"]
    if loader_first != layout["KITE_LOADER_ORIGIN"]:
        raise ValueError(f"the loader starts at {loader_first:#x}, not {layout['KITE_LOADER_ORIGIN']:#x}")
    if loader_end > reserve_end:
        raise ValueError(f"the loader ends at {loader_end:#x}, past its reserve ({reserve_end:#x})")
    if app_first != layout["KITE_APP_ORIGIN"]:
        raise ValueError(f"the application starts at {app_first:#x}, not {layout['KITE_APP_ORIGIN']:#x}")


def build(layout, loader_hex, app_hex, uf2conv, out):
    """Write the combined UF2 to @p out and return the address map as printable text."""
    loader_base, loader_image = uf2_tools.merged_image([loader_hex])
    app_base, app_image = uf2_tools.merged_image([app_hex])
    check_images(layout, (loader_base, loader_base + len(loader_image)), (app_base, app_base + len(app_image)))
    base, image = uf2_tools.merged_image([loader_hex, app_hex])
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        combined = Path(tmp) / "handover.bin"
        combined.write_bytes(image)
        uf2_tools.bin_to_uf2(uf2conv, combined, base, out)
    state = layout["KITE_LOADER_ORIGIN"] + layout["KITE_LOADER_SIZE"]
    return "\n".join([
        f"loader       {loader_base:#08x} .. {loader_base + len(loader_image):#08x}  {len(loader_image)} bytes"
        f" of {layout['KITE_LOADER_SIZE']:#x} reserved",
        f"state page   {state:#08x} .. {app_base:#08x}  erased by the install",
        f"application  {app_base:#08x} .. {app_base + len(app_image):#08x}  {len(app_image)} bytes",
        f"{out}  {out.stat().st_size} bytes",
    ])


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("loader_hex", type=Path)
    parser.add_argument("app_hex", type=Path)
    parser.add_argument("--uf2conv", type=Path, required=True, help="the Adafruit core's tools/uf2conv/uf2conv.py")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        print(build(read_layout((ROOT / "platformio.ini").read_text()), args.loader_hex, args.app_hex, args.uf2conv,
                    args.out))
    except ValueError as error:
        print(f"handover_uf2: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
