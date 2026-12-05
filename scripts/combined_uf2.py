"""One UF2 that installs a board's loader, the record that makes its application valid, and the application.

    python3 scripts/combined_uf2.py --board BOARD --uf2conv FILE --out FILE

`make loader-uf2` builds the board's loader and application and runs this. The flash layout of the board's SoftDevice
variant is read from loader/layout.h (scripts/layout_header.py), the one place it is written down, and the images are
checked against it before anything is written. The UF2 covers everything from the loader to the end of the
application: the gap behind the loader and the state page are in it as erased flash, except for the state record,
which names the application (its size, its SHA-256, its version and protocol), so the loader starts it at the first
boot. Installing it also erases a state page that an earlier firmware may have left data in. The application's
version is the one the build was given (scripts/pio_version.py). The release files (scripts/release_files.py) use build()
for the UF2 and application_body() for the application image that the hub sends.
"""

import argparse
import hashlib
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import layout_header  # noqa: E402
import pio_version  # noqa: E402
import state_record  # noqa: E402
import uf2_tools  # noqa: E402

ROOT = Path(__file__).parent.parent


def check_images(layout, loader_range, app_range):
    """Raise ValueError unless the loader lies inside its reserve and the application starts at its origin and ends
    below the bootloader.

    Each range is `(first byte, one past the last byte)` of an image; @p layout is layout_header.layout_of()."""
    loader_first, loader_end = loader_range
    app_first, app_end = app_range
    if loader_first != layout["loader_origin"]:
        raise ValueError(f"the loader starts at {loader_first:#x}, not {layout['loader_origin']:#x}")
    if loader_end > layout["state_origin"]:
        raise ValueError(f"the loader ends at {loader_end:#x}, past its reserve ({layout['state_origin']:#x})")
    if app_first != layout["app_origin"]:
        raise ValueError(f"the application starts at {app_first:#x}, not {layout['app_origin']:#x}")
    if app_end > layout["flash_end"]:
        raise ValueError(f"the application ends at {app_end:#x}, past the flash it may use ({layout['flash_end']:#x})")


def application_body(layout, app_hex):
    """The application as the loader stores it: the bytes of @p app_hex, which start at the layout's application origin
    and end below the bootloader. This is the body of the application image the hub sends (its header is Bridle's,
    `bridle.build_image()`), and exactly the bytes the combined UF2 holds at the application origin. Raises
    ValueError when the image is not where the layout says."""
    base, body = uf2_tools.merged_image([app_hex])
    if base != layout["app_origin"]:
        raise ValueError(f"the application starts at {base:#x}, not {layout['app_origin']:#x}")
    if base + len(body) > layout["flash_end"]:
        raise ValueError(f"the application ends at {base + len(body):#x}, past the flash it may use ({layout['flash_end']:#x})")
    return body


def combined_image(layout, loader_hex, app_hex, version, proto):
    """`(base, image, loader_len, app_len)`: the bytes from the loader's start to the application's end, with the state
    record of the application in the state page. @p version is the application's firmware version and @p proto its
    `(major, minor)` protocol version, for the record. Raises ValueError when an image is not where the layout says."""
    loader_base, loader_image = uf2_tools.merged_image([loader_hex])
    app_base, app = uf2_tools.merged_image([app_hex])
    check_images(layout, (loader_base, loader_base + len(loader_image)), (app_base, app_base + len(app)))
    base, image = uf2_tools.merged_image([loader_hex, app_hex])
    record = state_record.encode_record(len(app), proto[0], proto[1], version, hashlib.sha256(app).digest())
    at = layout["state_origin"] - base
    return base, image[:at] + record + image[at + len(record):], len(loader_image), len(app)


def build(layout, loader_hex, app_hex, version, proto, uf2conv, out):
    """Write the combined UF2 to @p out and return the address map as printable text (see combined_image())."""
    base, image, loader_len, app_len = combined_image(layout, loader_hex, app_hex, version, proto)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        combined = Path(tmp) / "combined.bin"
        combined.write_bytes(image)
        uf2_tools.bin_to_uf2(uf2conv, combined, base, out)
    return "\n".join([
        f"loader       {base:#08x} .. {base + loader_len:#08x}  {loader_len} bytes of {layout['loader_size']:#x} reserved",
        f"state page   {layout['state_origin']:#08x} .. {layout['app_origin']:#08x}  the record of the application",
        f"application  {layout['app_origin']:#08x} .. {layout['app_origin'] + app_len:#08x}  {app_len} bytes, version {version}",
        f"{out}  {out.stat().st_size} bytes",
    ])


def firmware_version(defines):
    """The KITE_FW_VERSION among @p defines (a build's CPPDEFINES as SCons keeps them), without the quoting."""
    for define in defines:
        if isinstance(define, (tuple, list)) and define[0] == "KITE_FW_VERSION":
            return str(define[1]).replace("\\", "").strip('"')
    raise ValueError("the build has no KITE_FW_VERSION")


def protocol_of(bridle_version_text):
    """`(major, minor)` of the `protocol=` line of BRIDLE_VERSION: the protocol the application reports."""
    for line in bridle_version_text.splitlines():
        if line.startswith("protocol="):
            major, minor = line.split("=", 1)[1].strip().split(".")
            return int(major), int(minor)
    raise ValueError("BRIDLE_VERSION has no protocol= line")


def loader_image_path(root, board):
    """Where the loader's hex of @p board is kept for an upload: under `build/loader/`, outside `.pio/build`.

    PlatformIO deletes every environment's build directory when the project checksum changes, and the checksum covers
    the environment variables that override options (`PLATFORMIO_UPLOAD_PORT` above all, which `scripts/upload.sh`
    sets to a node that changes with every attempt). The upload run is therefore a different project from the build of
    the loader before it, and its clean-up would remove the loader's image if it stayed in its build directory.
    """
    return Path(root) / "build" / "loader" / f"loader_{board}.hex"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--board", required=True, help="a PlatformIO application environment, e.g. xiao_nrf52840")
    parser.add_argument("--uf2conv", type=Path, required=True, help="the Adafruit core's tools/uf2conv/uf2conv.py")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args(argv)
    pio = ROOT / ".pio" / "build"
    try:
        layout = layout_header.layout_of(layout_header.softdevice_of((ROOT / "platformio.ini").read_text(), args.board))
        version = pio_version.version_from_describe(pio_version.describe(ROOT))
        proto = protocol_of((ROOT / "BRIDLE_VERSION").read_text())
        print(build(layout, pio / f"loader_{args.board}" / "firmware.hex", pio / args.board / "firmware.hex", version,
                    proto, args.uf2conv, args.out))
    except (ValueError, OSError) as error:
        print(f"combined_uf2: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
