"""Shared helpers for turning firmware images into UF2 files for the boards' UF2 bootloader.

Used by the PlatformIO post-build step (`scripts/pio_uf2.py`) and by `scripts/combined_uf2.py`, so the nRF52840's family id and
the reading of Intel HEX files live in one place.
"""

import subprocess
import sys
from pathlib import Path

#: The nRF52840 family id: the bootloader rejects a UF2 whose id is another chip family's.
NRF52840_FAMILY_ID = "0xADA52840"

#: The byte an erased flash cell reads as, and so the fill between two images.
ERASED = 0xFF


def hex_records(hex_path):
    """Return the data records of an Intel HEX file as `(byte address, bytes)` pairs, in file order. Extended-segment
    (type 02, a paragraph number) and extended-linear (type 04) address records are applied."""
    base, records = 0, []
    for line in Path(hex_path).read_text().splitlines():
        raw = bytes.fromhex(line.strip()[1:])
        length, offset, kind = raw[0], (raw[1] << 8) | raw[2], raw[3]
        if kind == 0 and length:
            records.append((base + offset, raw[4:4 + length]))
        elif kind == 2:
            base = ((raw[4] << 8) | raw[5]) << 4
        elif kind == 4:
            base = ((raw[4] << 8) | raw[5]) << 16
    return records


def lowest_address(hex_path):
    """Return the lowest data byte address of an Intel HEX file."""
    records = hex_records(hex_path)
    if not records:
        raise ValueError(f"{hex_path} holds no data")
    return min(address for address, _ in records)


def merged_image(hex_paths):
    """Return `(base, image)` for the data of several Intel HEX files: the bytes from the lowest to the highest address,
    the gaps filled with erased flash. Raises ValueError when two files put data on the same address."""
    owner, cells = {}, {}
    for path in hex_paths:
        for address, data in hex_records(path):
            for i, value in enumerate(data):
                if (address + i) in owner and owner[address + i] != str(path):
                    raise ValueError(f"{path} and {owner[address + i]} both put data at {address + i:#x}")
                owner[address + i] = str(path)
                cells[address + i] = value
    if not cells:
        raise ValueError("no data in " + ", ".join(map(str, hex_paths)))
    base, end = min(cells), max(cells) + 1
    image = bytearray([ERASED]) * (end - base)
    for address, value in cells.items():
        image[address - base] = value
    return base, bytes(image)


def bin_to_uf2(uf2conv, bin_path, base, uf2_path):
    """Convert @p bin_path, to be written at flash address @p base, to a UF2 with the nRF52840 family id, using the
    Adafruit core's `uf2conv.py` at @p uf2conv."""
    subprocess.run([sys.executable, str(uf2conv), str(bin_path), "-c", "-b", hex(base), "-f", NRF52840_FAMILY_ID,
                    "-o", str(uf2_path)], check=True)
