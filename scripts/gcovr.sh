#!/usr/bin/env bash
# gcovr, pinned, in a venv under build/tools/ (cached; a rerun with the same pin does nothing).
#
#   scripts/gcovr.sh ARGS...   run `gcovr ARGS...` with the pinned version
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
GCOVR_VERSION="8.6"
VENV="$REPO_ROOT/build/tools/gcovr-venv"
# The stamp names the tool version and the interpreter's major.minor: a venv keeps its packages under
# lib/pythonX.Y, so after a system Python upgrade it would import nothing and has to be rebuilt.
PYTHON_TAG="$(python3 -c 'import sys; print("py%d.%d" % sys.version_info[:2])')"
STAMP="$VENV/.gcovr-$GCOVR_VERSION-$PYTHON_TAG"

if [[ ! -f "$STAMP" ]]; then
  rm -rf "$VENV"
  python3 -m venv "$VENV" || { echo "gcovr.sh: python3 -m venv failed: install python3-venv" >&2; exit 2; }
  "$VENV/bin/python3" -m pip install -q "gcovr==$GCOVR_VERSION" || { echo "gcovr.sh: installing gcovr failed" >&2; exit 2; }
  touch "$STAMP"
fi
cd "$REPO_ROOT"
exec "$VENV/bin/gcovr" "$@"
