#!/usr/bin/env python3
# Rules are Kite's own; the shape (scan, classify, allowlist, self-test) follows
# home_io_control's scripts/check-include-graph.py.
"""Kite's layering rules, checked on every #include under src/ and sim/.

1. `src/core` includes only `src/core`, `src/hal`, the generated `bridle_protocol.h`, and the C/C++
   standard library: never chip, Arduino or nrfx headers, and never `src/models` (the core reads
   chip facts only through `RadioHal`). That is what lets it build on the host.
2. `src/hal` includes only `src/hal`, the generated headers and the standard library: the
   interfaces depend on nothing else.
3. `src/models` includes only `src/hal`, `src/models`, `src/core` (for the shared 802.15.4 profile
   facts), the generated headers and the standard library. Ports and the simulator include models.
4. `src/ports/<port>` includes no other port.
5. `src/boards` includes nothing of the project, only the standard library: a board names pins and
   which ports it has, and `main.cpp`, the one composition root, wires them up.
6. `sim/` includes no port: it implements the same `src/hal` interfaces for the host.

Project headers are included by their path under `src/` (`#include "core/codec/cobs.h"`).
Run via `make include-graph`, part of `make lint`.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.M)
GENERATED = {"bridle_protocol.h", "bridle_vectors.h"}
# The C and C++ standard headers core code may use (no platform headers).
STD_HEADERS = {
    "algorithm", "array", "atomic", "cassert", "cinttypes", "climits", "cstdarg", "cstddef", "cstdint", "cstdio", "cstdlib",
    "cstring", "iterator", "limits", "new", "optional", "type_traits", "utility",
}


def layer(path: str) -> str:
    """The layer of a repo-relative path: core, hal, models, ports/<name>, boards, sim, main or other."""
    parts = Path(path).parts
    if parts[:2] == ("src", "ports") and len(parts) > 3:
        return f"ports/{parts[2]}"
    if parts[0] == "src" and len(parts) > 2 and parts[1] in ("core", "hal", "models", "boards"):
        return parts[1]
    if parts[0] == "sim":
        return "sim"
    if path == "src/main.cpp":
        return "main"
    return "other"


def violations(path: str, text: str) -> list[str]:
    """Every include in `text` (the file at repo-relative `path`) that breaks a rule."""
    src_layer = layer(path)
    out = []
    for bracket, name in INCLUDE_RE.findall(text):
        std = bracket == "<" and name in STD_HEADERS
        target = layer(f"src/{name}") if bracket == '"' else "system"
        if src_layer == "core" and not (std or name in GENERATED or target in ("core", "hal")):
            out.append(f"{path}: core includes {bracket}{name}: only core, hal, generated headers and the standard library")
        elif src_layer == "hal" and not (std or name in GENERATED or target == "hal"):
            out.append(f"{path}: hal includes {bracket}{name}: only hal, generated headers and the standard library")
        elif src_layer == "models" and not (std or name in GENERATED or target in ("hal", "models", "core")):
            out.append(f"{path}: models includes {bracket}{name}: only hal, core, models, generated headers and the standard library")
        elif src_layer.startswith("ports/") and target.startswith("ports/") and target != src_layer:
            out.append(f"{path}: {src_layer} includes another port, {name}")
        elif src_layer == "boards" and not std:
            out.append(f"{path}: a board file includes {bracket}{name}; boards only name pins and ports")
        elif src_layer == "sim" and target.startswith("ports/"):
            out.append(f"{path}: sim includes a port, {name}; it implements src/hal instead")
    return out


def main() -> int:
    errors = []
    files = [p for d in ("src", "sim") for p in sorted((REPO_ROOT / d).rglob("*")) if p.suffix in (".h", ".cpp")]
    for path in files:
        errors += violations(str(path.relative_to(REPO_ROOT)), path.read_text(encoding="utf-8"))
    for e in errors:
        print(f"include-graph: {e}", file=sys.stderr)
    if errors:
        return 1
    print(f"include-graph: OK ({len(files)} files)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
