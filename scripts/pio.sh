#!/usr/bin/env bash
# PlatformIO, pinned, in a venv under build/tools/ (cached; a rerun with the same pin does nothing).
#
#   scripts/pio.sh ARGS...   run `pio ARGS...` with the pinned version
#
# The platform version is pinned in platformio.ini; this pins the PlatformIO Core that reads it.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PIO_VERSION="6.2.0"
VENV="$REPO_ROOT/build/tools/pio-venv"
# The stamp names the tool version and the interpreter's major.minor: a venv keeps its packages under
# lib/pythonX.Y, so after a system Python upgrade it would import nothing and has to be rebuilt.
PYTHON_TAG="$(python3 -c 'import sys; print("py%d.%d" % sys.version_info[:2])')"
STAMP="$VENV/.platformio-$PIO_VERSION-$PYTHON_TAG"

if [[ ! -f "$STAMP" ]]; then
  rm -rf "$VENV"
  python3 -m venv "$VENV" || { echo "pio.sh: python3 -m venv failed: install python3-venv" >&2; exit 2; }
  "$VENV/bin/python3" -m pip install -q "platformio==$PIO_VERSION" || { echo "pio.sh: installing platformio failed" >&2; exit 2; }
  touch "$STAMP"
fi
cd "$REPO_ROOT"
exec "$VENV/bin/pio" "$@"
