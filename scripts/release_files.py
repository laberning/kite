"""The files of a Kite release: per board a combined .uf2 and an application image, their SHA256SUMS and the release notes.

    build/tools/venv/bin/python scripts/release_files.py --out build/release --uf2conv FILE [--expect-tag vX.Y.Z] BOARD...

`make release-files` runs it after `make build-all`, and the release workflow runs that on a pushed tag. The version is
the firmware's own (`scripts/pio_version.py`, from `git describe`), so a file's name always says what its `ready` reports.
With --expect-tag the version must be that tag's: a dirty tree or a commit after the tag is refused, and nothing is written.

The two files of a board hold the same application, built once:

- `kite-<version>-<board>.uf2` installs the loader, the record of the application and the application
  (scripts/combined_uf2.py), by dragging it onto the board's bootloader drive;
- `kite-<version>-<board>.image` is the application behind Bridle's image header (board, version, protocol, length,
  SHA-256; SPECIFICATION.md §3.3), the file a host sends to the loader to update a board over its UART wires.
"""

import argparse
import hashlib
import re
import shutil
import sys
from pathlib import Path

from bridle import bridle  # the pinned wheel of build/tools/venv

sys.path.insert(0, str(Path(__file__).parent))
import combined_uf2  # noqa: E402
import layout_header  # noqa: E402
import loader_version  # noqa: E402
import pio_version  # noqa: E402

ROOT = Path(__file__).parent.parent

#: What each PlatformIO environment is, for the release notes: the board and the radios its firmware drives.
BOARDS = {
    "itsybitsy_nrf52840": "Adafruit ItsyBitsy nRF52840 Express: 2.4 GHz",
    "xiao_nrf52840": "Seeed XIAO nRF52840: 2.4 GHz",
    "xiao_nrf52840_sx1262": "Seeed XIAO nRF52840 with the Wio-SX1262: 2.4 GHz and 868 MHz",
    "feather_nrf52840": "Adafruit Feather nRF52840 Express: 2.4 GHz",
}

BOARD_NAME_RE = re.compile(r'static constexpr const char \*(?:SX1262_BOARD_NAME|NAME) = "([^"]+)";')


def file_name(version, board):
    """The release file name of a board's combined .uf2."""
    return f"kite-{version}-{board}.uf2"


def image_name(version, board):
    """The release file name of a board's application image."""
    return f"kite-{version}-{board}.image"


def board_name(root, environment):
    """The `board` of `ready` that environment @p environment reports, read from its board header
    (src/boards/<environment>.h): the name an update image must carry for the loader to take it."""
    found = BOARD_NAME_RE.search((Path(root) / "src" / "boards" / f"{environment}.h").read_text())
    if found is None:
        raise ValueError(f"src/boards/{environment}.h names no board")
    return found.group(1)


def protocol(bridle_version_text):
    """The Bridle protocol version `BRIDLE_VERSION` names ("0.6"), or "unknown"."""
    for line in bridle_version_text.splitlines():
        if line.startswith("protocol="):
            return line.split("=", 1)[1].strip()
    return "unknown"


def notes(version, boards, proto, loader):
    """The release notes: what each file is for and how to use it."""
    rows = "\n".join(f"| {BOARDS[b]} | `{file_name(version, b)}` | `{image_name(version, b)}` |" for b in boards)
    return f"""Kite {version}, the Bridle co-processor firmware for protocol {proto}.

| Board | First install (loader and firmware) | Update over the wires (firmware only) |
|---|---|---|
{rows}

To install a board: double-tap its reset button, and drag the board's `.uf2` onto the drive that appears. The `.uf2` holds
the update loader and Kite together; the board restarts with the new firmware, and its `ready` event reports `fw_version`
{version}.

The update loader is version {loader}. It has a version of its own, which it reports as its `fw_version` while it
runs, and which changes only when the loader's code does, not with a Kite release.

The `.image` file is Kite alone behind a header that names its board, version, protocol, length and SHA-256. A host that
speaks the update messages of the Bridle protocol sends it to the loader on the board's UART to replace the firmware
without USB; it is not a file to drag onto the drive. The loader takes only the image of its own board.

The UART runs at 1 Mbaud, the protocol's default; set the host's UART to the same rate. `SHA256SUMS` holds the hash of
every file.
"""


def write_release(version, boards, build_dir, out, proto, uf2conv, root=ROOT):
    """Write each board's combined .uf2 and application image into `out` under their release names, and SHA256SUMS
    and release-notes.md. @p build_dir is PlatformIO's build directory (every board's application and loader built
    there), @p proto the `(major, minor)` protocol the application reports, @p uf2conv the Adafruit core's converter.
    Returns the written .uf2 and .image paths. Raises FileNotFoundError when a board or its loader was not built."""
    hexes = {b: (build_dir / f"loader_{b}" / "firmware.hex", build_dir / b / "firmware.hex") for b in boards}
    missing = [str(path) for pair in hexes.values() for path in pair if not path.is_file()]
    if missing:
        raise FileNotFoundError(f"no firmware under {build_dir}: {', '.join(missing)} (run make build-all)")
    ini = (Path(root) / "platformio.ini").read_text()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    written = []
    for board in boards:
        layout = layout_header.layout_of(layout_header.softdevice_of(ini, board))
        loader_hex, app_hex = hexes[board]
        target = out / file_name(version, board)
        combined_uf2.build(layout, loader_hex, app_hex, version, proto, uf2conv, target)
        image = out / image_name(version, board)
        image.write_bytes(bridle.build_image(combined_uf2.application_body(layout, app_hex), board_name(root, board), version, proto))
        written += [target, image]
    sums = "".join(f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.name}\n" for p in written)
    (out / "SHA256SUMS").write_text(sums)
    (out / "release-notes.md").write_text(notes(version, boards, f"{proto[0]}.{proto[1]}", loader_version.version(root)))
    return written


def check_version(version, expect_tag):
    """None when the version is the one the tag names, else the reason it is not."""
    if expect_tag is None:
        return None
    wanted = expect_tag[1:] if expect_tag.startswith("v") else expect_tag
    if version != wanted:
        return (f"the firmware reports {version}, the tag {expect_tag} names {wanted} "
                "(a dirty tree, or a commit that is not the tagged one)")
    return None


DEADLINE_HEADER = ROOT / "src" / "core" / "reading_deadline.h"
PLACEHOLDER_LINE = re.compile(r"^static constexpr bool BOUNDS_ARE_PLACEHOLDERS = (true|false);", re.MULTILINE)


def check_reading_bounds(header_text):
    """None when the `get_rssi` reply bounds in the firmware's reading deadline are the specification's, else the
    reason a release is refused: the figures are placeholders (or the flag that says so cannot be found)."""
    found = PLACEHOLDER_LINE.search(header_text)
    if found is None:
        return "src/core/reading_deadline.h has no BOUNDS_ARE_PLACEHOLDERS line: the release check cannot tell"
    if found.group(1) == "true":
        return ("the get_rssi reply bounds in src/core/reading_deadline.h are placeholders: take the specification's "
                "figures and clear BOUNDS_ARE_PLACEHOLDERS before a release")
    return None


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", type=Path, required=True, help="directory to write the release files into")
    parser.add_argument("--expect-tag", help="refuse unless the firmware's version is this tag's (vX.Y.Z)")
    parser.add_argument("--uf2conv", type=Path, required=True, help="the Adafruit core's tools/uf2conv/uf2conv.py")
    parser.add_argument("--build-dir", type=Path, default=ROOT / ".pio" / "build", help="PlatformIO's build directory")
    parser.add_argument("boards", nargs="+", help="PlatformIO environments to release")
    args = parser.parse_args(argv)

    unknown = [b for b in args.boards if b not in BOARDS]
    if unknown:
        parser.error(f"no description for {', '.join(unknown)}: add it to BOARDS in {Path(__file__).name}")
    version = pio_version.version_from_describe(pio_version.describe(ROOT))
    reason = check_version(version, args.expect_tag)
    if reason:
        print(f"release_files.py: {reason}", file=sys.stderr)
        return 1
    reason = check_reading_bounds(DEADLINE_HEADER.read_text())
    if reason:
        print(f"release_files.py: {reason}", file=sys.stderr)
        return 1
    try:
        proto = combined_uf2.protocol_of((ROOT / "BRIDLE_VERSION").read_text())
        written = write_release(version, args.boards, args.build_dir, args.out, proto, args.uf2conv)
    except (FileNotFoundError, ValueError) as error:
        print(f"release_files.py: {error}", file=sys.stderr)
        return 1
    for path in written:
        print(path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
