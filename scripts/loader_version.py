"""The hash that ties the loader's version (loader/loader_version.h) to the loader's sources.

    python3 scripts/loader_version.py        prints the version and the hash

The loader never changes once released, so its version moves only with its code (see loader_version.h). The hash
covers every file of `loader/` except the version header itself (this includes the flash layout, `loader/layout.h`), and
the files outside `loader/` that the loader's build compiles or includes: the codec's framing, Bridle's protocol header,
the byte ring, the board headers, and the nRF52840 reset, UART, GPIO and peripheral headers.
`scripts/loader_version_test.py` holds the pair (version, hash) of the released loader and follows the loader's includes
to check that this list is complete.
"""

import hashlib
import re
from pathlib import Path

ROOT = Path(__file__).parent.parent
VERSION_HEADER = ROOT / "loader" / "loader_version.h"
#: Files and directories outside loader/ that the loader's build includes (platformio.ini `[loader]`).
SHARED = ["src/bridle/bridle_protocol.h", "src/core/byte_ring.h", "src/core/codec", "src/core/time.h",
          "src/core/uart_timing.h", "src/hal/link_hal.h", "src/boards", "src/selected_board.h",
          "src/models/nrf52840_loader.h", "src/models/nrf52840_reset.h", "src/models/nrf52840_reset.cpp",
          "src/models/nrf52840_uarte_rx.h", "src/ports/nrf52840/gpio.h", "src/ports/nrf52840/peripherals.h",
          "src/ports/nrf52840/uarte_baud.h", "src/ports/nrf52840/uarte_rx_counter.h"]


def version(root=ROOT):
    """The version string of loader/loader_version.h."""
    found = re.search(r'kLoaderVersion = "([^"]+)";', (Path(root) / "loader" / "loader_version.h").read_text())
    if found is None:
        raise ValueError("loader/loader_version.h has no kLoaderVersion")
    return found.group(1)


def source_files(root=ROOT):
    """The files the hash covers, sorted by their path relative to @p root."""
    root = Path(root)
    files = [p for p in (root / "loader").rglob("*") if p.is_file() and p.name != "loader_version.h"]
    for name in SHARED:
        path = root / name
        files += [p for p in path.rglob("*") if p.is_file()] if path.is_dir() else [path]
    return sorted(set(files), key=lambda p: p.relative_to(root).as_posix())


def sources_hash(root=ROOT):
    """SHA-256 over the relative path and the bytes of every covered file."""
    digest = hashlib.sha256()
    for path in source_files(root):
        digest.update(path.relative_to(root).as_posix().encode() + b"\0" + path.read_bytes() + b"\0")
    return digest.hexdigest()


if __name__ == "__main__":
    print(version(), sources_hash())
