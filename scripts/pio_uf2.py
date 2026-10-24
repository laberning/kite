"""PlatformIO post-build step: turn firmware.hex into firmware.uf2 for the boards' UF2 bootloader.

The nordicnrf52 platform only emits .hex and a serial-DFU .zip. A .uf2 is flashed by double-tapping
reset and dragging the file onto the drive that appears, which needs no serial port (so it works
from WSL2, where the USB device belongs to Windows). The converter is the one the Adafruit core
ships. The flash base is read from the .hex itself, so the SoftDevice offset of each board (S140
6.1.1 at 0x26000, S140 7.3.0 at 0x27000) is never repeated here. uf2conv's own .hex reader is not
used: it takes an extended-segment record (type 02, a paragraph number) as a byte address, which
puts the image at 0x2000 instead of 0x26000, inside the bootloader's reach.
"""

import subprocess
from pathlib import Path

Import("env")  # noqa: F821  (provided by PlatformIO's SCons)

# The nRF52840 family id: the bootloader rejects a UF2 whose id is another chip family's.
NRF52840_FAMILY_ID = "0xADA52840"


def lowest_address(hex_path):
    """Return the lowest data byte address of an Intel HEX file (record types 00, 02 and 04)."""
    base, lowest = 0, None
    for line in hex_path.read_text().splitlines():
        raw = bytes.fromhex(line.strip()[1:])
        length, offset, kind = raw[0], (raw[1] << 8) | raw[2], raw[3]
        if kind == 0 and length:
            addr = base + offset
            lowest = addr if lowest is None else min(lowest, addr)
        elif kind == 2:
            base = ((raw[4] << 8) | raw[5]) << 4
        elif kind == 4:
            base = ((raw[4] << 8) | raw[5]) << 16
    if lowest is None:
        raise ValueError(f"{hex_path} holds no data")
    return lowest


def make_uf2(target, source, env):  # noqa: ARG001
    """Convert the freshly built firmware.hex to a .uf2 beside it. The hex is named explicitly: the
    action runs for the .hex target, but PlatformIO passes the .elf in the first argument."""
    hex_path = Path(env.subst("$BUILD_DIR/${PROGNAME}.hex"))
    bin_path = hex_path.with_suffix(".bin")
    uf2_path = hex_path.with_suffix(".uf2")
    core = Path(env.PioPlatform().get_package_dir("framework-arduinoadafruitnrf52"))
    subprocess.run([env.subst("$OBJCOPY"), "-I", "ihex", "-O", "binary", str(hex_path), str(bin_path)],
                   check=True)
    subprocess.run([env.subst("$PYTHONEXE"), str(core / "tools" / "uf2conv" / "uf2conv.py"),
                    str(bin_path), "-c", "-b", hex(lowest_address(hex_path)),
                    "-f", NRF52840_FAMILY_ID, "-o", str(uf2_path)], check=True)
    print(f"UF2: {uf2_path}")


env.AddPostAction("$BUILD_DIR/${PROGNAME}.hex", make_uf2)  # noqa: F821
