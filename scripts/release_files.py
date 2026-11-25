"""The files of a Kite release: one .uf2 per board, their SHA256SUMS and the release notes.

    python3 scripts/release_files.py --out build/release [--expect-tag vX.Y.Z] BOARD...

`make release-files` runs it after `make build-all`, and the release workflow runs that on a pushed tag. The version is
the firmware's own (`scripts/pio_version.py`, from `git describe`), so a file's name always says what its `ready` reports.
With --expect-tag the version must be that tag's: a dirty tree or a commit after the tag is refused, and nothing is written.
"""

import argparse
import hashlib
import re
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import pio_version  # noqa: E402

ROOT = Path(__file__).parent.parent

#: What each PlatformIO environment is, for the release notes: the board and the radios its firmware drives.
BOARDS = {
    "itsybitsy_nrf52840": "Adafruit ItsyBitsy nRF52840 Express: 2.4 GHz",
    "xiao_nrf52840": "Seeed XIAO nRF52840: 2.4 GHz",
    "xiao_nrf52840_sx1262": "Seeed XIAO nRF52840 with the Wio-SX1262: 2.4 GHz and 868 MHz",
    "feather_nrf52840": "Adafruit Feather nRF52840 Express: 2.4 GHz",
}


def file_name(version, board):
    """The release file name of a board's .uf2."""
    return f"kite-{version}-{board}.uf2"


def protocol(bridle_version_text):
    """The Bridle protocol version `BRIDLE_VERSION` names ("0.6"), or "unknown"."""
    for line in bridle_version_text.splitlines():
        if line.startswith("protocol="):
            return line.split("=", 1)[1].strip()
    return "unknown"


def notes(version, boards, proto):
    """The release notes: what each file is for and how to flash it."""
    rows = "\n".join(f"| `{file_name(version, b)}` | {BOARDS[b]} |" for b in boards)
    return f"""Kite {version}, the Bridle co-processor firmware for protocol {proto}.

| File | Board |
|---|---|
{rows}

To flash a board: double-tap its reset button, and drag the board's `.uf2` onto the drive that appears. The board
restarts with the new firmware; its `ready` event reports `fw_version` {version}.

The UART runs at 1 Mbaud, the protocol's default; set the host's UART to the same rate. `SHA256SUMS` holds the hash of
every file.
"""


def write_release(version, boards, build_dir, out, proto):
    """Copy each board's firmware.uf2 from `build_dir` into `out` under its release name, and write SHA256SUMS and
    release-notes.md. Returns the list of written .uf2 paths. Raises FileNotFoundError when a board was not built."""
    missing = [b for b in boards if not (build_dir / b / "firmware.uf2").is_file()]
    if missing:
        raise FileNotFoundError(f"no firmware.uf2 for {', '.join(missing)} under {build_dir} (run make build-all)")
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    written = []
    for board in boards:
        target = out / file_name(version, board)
        shutil.copyfile(build_dir / board / "firmware.uf2", target)
        written.append(target)
    sums = "".join(f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.name}\n" for p in written)
    (out / "SHA256SUMS").write_text(sums)
    (out / "release-notes.md").write_text(notes(version, boards, proto))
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
    proto = protocol((ROOT / "BRIDLE_VERSION").read_text())
    try:
        written = write_release(version, args.boards, args.build_dir, args.out, proto)
    except FileNotFoundError as error:
        print(f"release_files.py: {error}", file=sys.stderr)
        return 1
    for path in written:
        print(path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
