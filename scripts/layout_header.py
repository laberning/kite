"""The one reader of loader/layout.h for the build: the flash layout of each SoftDevice variant.

The layout is written down once, as `static constexpr uint32_t kName = 0x...;` lines of that header (the C++ and its
host tests use them there). The PlatformIO pre-step (`scripts/pio_layout.py`), the size check (`scripts/loader_size.py`)
and the combined UF2 (`scripts/combined_uf2.py`) read the same lines through this module, so no address is repeated.
"""

import re
from pathlib import Path

ROOT = Path(__file__).parent.parent
LAYOUT_HEADER = ROOT / "loader" / "layout.h"
#: The SoftDevice variants, by the name `custom_softdevice` carries in platformio.ini, and their prefix in the header.
VARIANTS = {"s140_v6": "kS140V6", "s140_v7": "kS140V7"}
#: The SoftDevice id a serial DFU package names as the one it needs (`--sd-req`): S140 6.1.1 and S140 7.3.0.
SD_FWID = {"s140_v6": "0x00B6", "s140_v7": "0x0123"}
PAGE_BYTES = 4096
CONSTANT_RE = re.compile(r"^static constexpr uint32_t (k\w+) = (0x[0-9A-Fa-f]+);", re.MULTILINE)


def read_constants(text):
    """Every `static constexpr uint32_t kName = 0x...;` of @p text as a dict of name to int."""
    return {name: int(value, 16) for name, value in CONSTANT_RE.findall(text)}


def layout_of(variant, text=None):
    """The layout of @p variant (a key of VARIANTS) as a dict: loader_origin, loader_size, state_origin, state_size,
    app_origin, flash_end. Raises ValueError for an unknown variant, a missing constant or a layout with a gap, an
    overlap or an area that does not start on a page."""
    if variant not in VARIANTS:
        raise ValueError(f"unknown SoftDevice variant {variant!r}; use one of {', '.join(VARIANTS)}")
    constants = read_constants(LAYOUT_HEADER.read_text() if text is None else text)
    prefix = VARIANTS[variant]
    wanted = {f"{prefix}LoaderOrigin": "loader_origin", f"{prefix}AppOrigin": "app_origin",
              "kLoaderReserve": "loader_size", "kStateSize": "state_size", "kFlashEnd": "flash_end"}
    missing = [name for name in wanted if name not in constants]
    if missing:
        raise ValueError(f"loader/layout.h does not define {', '.join(missing)}")
    layout = {key: constants[name] for name, key in wanted.items()}
    layout["state_origin"] = layout["loader_origin"] + layout["loader_size"]
    if layout["app_origin"] != layout["state_origin"] + layout["state_size"]:
        raise ValueError(f"{variant}: the application does not start right behind the state page")
    for key in ("loader_origin", "loader_size", "state_size", "app_origin", "flash_end"):
        if layout[key] % PAGE_BYTES:
            raise ValueError(f"{variant}: {key} is not a multiple of the {PAGE_BYTES}-byte page")
    if layout["app_origin"] >= layout["flash_end"]:
        raise ValueError(f"{variant}: the application area is empty")
    return layout


def softdevice_of(ini_text, environment):
    """The `custom_softdevice` of environment @p environment in platformio.ini text @p ini_text. Raises ValueError when
    the environment or the option is missing."""
    section = re.search(rf"^\[env:{re.escape(environment)}\]\n(.*?)(?=^\[|\Z)", ini_text, re.MULTILINE | re.DOTALL)
    if section is None:
        raise ValueError(f"platformio.ini has no environment {environment}")
    option = re.search(r"^custom_softdevice\s*=\s*(\S+)", section.group(1), re.MULTILINE)
    if option is None:
        raise ValueError(f"environment {environment} has no custom_softdevice")
    return option.group(1)
