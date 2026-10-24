#!/usr/bin/env bash
# Upload a firmware over serial DFU, and say so when it did not work.
#
#   scripts/upload.sh ENV [TRIES]     PlatformIO environment ENV, up to TRIES attempts (default 3)
#
# PlatformIO prints "SUCCESS" even when the DFU tool gave up, and the pinless reset into the
# bootloader (the 1200 bps touch) is not reliable: the board may not be in the bootloader yet when
# the first packet goes out. So the outcome is read from the tool's own words, and a failed attempt
# is repeated. Put the upload port in PLATFORMIO_UPLOAD_PORT when more than one board is attached.
set -uo pipefail

ENV_NAME="${1:?usage: upload.sh ENV [TRIES]}"
TRIES="${2:-3}"
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PIO="${KITE_PIO:-$REPO_ROOT/scripts/pio.sh}"  # the PlatformIO wrapper; the self-test puts a fake one here

# A /dev/serial/by-id/ name is the application's: once the board is in the bootloader it has another,
# so a retry would aim at a path that is gone. The device node it points at stays.
if [[ -n "${PLATFORMIO_UPLOAD_PORT:-}" ]]; then
  PLATFORMIO_UPLOAD_PORT="$(realpath "$PLATFORMIO_UPLOAD_PORT")"
  export PLATFORMIO_UPLOAD_PORT
fi

for ((attempt = 1; attempt <= TRIES; attempt++)); do
  output="$("$PIO" run -e "$ENV_NAME" -t upload 2>&1 | tee /dev/stderr)"
  if grep -q "Device programmed" <<<"$output"; then
    exit 0
  fi
  echo "upload.sh: attempt $attempt of $TRIES did not program the device" >&2
done
echo "upload.sh: giving up; with the board attached to WSL2 (usbipd attach --wsl --auto-attach) try again, or double-tap reset and drag the .uf2" >&2
exit 1
