"""PlatformIO pre-build step: give the build the flash layout of the environment's SoftDevice variant.

An environment names its variant (`custom_softdevice = s140_v6` or `s140_v7`). This step reads that variant's layout
from loader/layout.h (scripts/layout_header.py) and hands it to the linker as symbols, which both linker scripts use
(`KITE_LOADER_ORIGIN`, `KITE_LOADER_SIZE`, `KITE_APP_ORIGIN`, `KITE_FLASH_END`), and to the compiler as the define
`KITE_S140_V6` or `KITE_S140_V7`. An application environment also gets `KITE_BEHIND_LOADER`: the build runs behind
the loader, so it reports the device capability `loader_entry` (spec §3.3). A loader environment
(`custom_image = loader`) does not.
"""

import sys
from pathlib import Path

try:
    Import("env")  # noqa: F821  (provided by PlatformIO's SCons)
except NameError:
    env = None  # imported by the tests

if env is not None:
    sys.path.insert(0, str(Path(env["PROJECT_DIR"]) / "scripts"))  # noqa: F821

from layout_header import layout_of  # noqa: E402


def build_settings(variant, is_loader):
    """The compiler defines and linker flags for @p variant: `(defines, link_flags)`. The loader environment gets no
    `KITE_BEHIND_LOADER`."""
    layout = layout_of(variant)
    defines = [f"KITE_{variant.upper()}"] + ([] if is_loader else ["KITE_BEHIND_LOADER"])
    symbols = {"KITE_LOADER_ORIGIN": layout["loader_origin"], "KITE_LOADER_SIZE": layout["loader_size"],
               "KITE_APP_ORIGIN": layout["app_origin"], "KITE_FLASH_END": layout["flash_end"]}
    return defines, [f"-Wl,--defsym={name}={value:#x}" for name, value in symbols.items()]


if env is not None:
    _variant = env.GetProjectOption("custom_softdevice")  # noqa: F821
    _defines, _link_flags = build_settings(_variant, env.GetProjectOption("custom_image", "") == "loader")  # noqa: F821
    env.Append(CPPDEFINES=_defines, LINKFLAGS=_link_flags)  # noqa: F821
