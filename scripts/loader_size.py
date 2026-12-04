"""How big the loader is, against the flash it reserves: python3 scripts/loader_size.py BOARD...

`make loader-size` builds the loader environments and runs this. The size of a board's loader is the span of its
image (`.pio/build/loader_<board>/firmware.hex`); the reserve is `kLoaderReserve` of loader/layout.h. The loader can
never be replaced over the link, so the reserve is fixed for ever once released: it leaves at least twice the
loader's size, and this fails when a loader grows past half of it (Kite ADR 0017). The same rule says what reserve a
loader of a given size would have been given, which is printed next to the real one.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import layout_header  # noqa: E402
import uf2_tools  # noqa: E402

ROOT = Path(__file__).parent.parent
#: The reserve is kept at this size while the loader measures at most half of it.
BASE_RESERVE = 32 * 1024
STEP = 4096


def rule_reserve(measured):
    """The reserve the rule gives a loader of @p measured bytes: 32 KB while it is at most 16 KB, otherwise the 4 KB
    step that leaves at least twice its size."""
    if measured <= BASE_RESERVE // 2:
        return BASE_RESERVE
    return (2 * measured + STEP - 1) // STEP * STEP


def measure(hex_path):
    """The bytes from the loader's first to its last byte in @p hex_path (its image, gaps included)."""
    _, image = uf2_tools.merged_image([hex_path])
    return len(image)


def report(sizes, reserve):
    """`(text, ok)`: one line per board and whether every loader is within half the reserve."""
    lines, ok = [], True
    for board, size in sizes.items():
        fits = size * 2 <= reserve
        ok = ok and fits
        lines.append(f"loader {board:<24} {size:>6} bytes of {reserve} reserved ({100 * size / reserve:4.1f} %), "
                     f"{'within' if fits else 'OVER'} half; the rule gives {rule_reserve(size)}")
    return "\n".join(lines), ok


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("boards", nargs="+")
    args = parser.parse_args(argv)
    reserve = layout_header.layout_of("s140_v7")["loader_size"]
    sizes = {}
    for board in args.boards:
        path = ROOT / ".pio" / "build" / f"loader_{board}" / "firmware.hex"
        if not path.is_file():
            print(f"loader_size: {path} does not exist: build the loader first", file=sys.stderr)
            return 1
        sizes[board] = measure(path)
    text, ok = report(sizes, reserve)
    print(text)
    if not ok:
        print("loader_size: a loader is over half of its reserve; the reserve is fixed for ever, so make it smaller "
              "or decide a new layout (Kite ADR 0017)", file=sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
