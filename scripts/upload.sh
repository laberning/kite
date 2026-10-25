#!/usr/bin/env bash
# Upload a firmware over serial DFU, and say so when it did not work.
#
#   scripts/upload.sh ENV [TRIES]     PlatformIO environment ENV, up to TRIES attempts (default 3)
#
# PlatformIO prints "SUCCESS" even when the DFU tool gave up, so the outcome is read from the tool's
# own words, and a failed attempt is repeated. The wait for the bootloader after the 1200 bps touch
# is scripts/pio_upload_wait.py (it tells the bootloader's port from the application's by its USB
# identity). Put the upload port in PLATFORMIO_UPLOAD_PORT when more than one board is attached.
set -uo pipefail

ENV_NAME="${1:?usage: upload.sh ENV [TRIES]}"
TRIES="${2:-3}"
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PIO="${KITE_PIO:-$REPO_ROOT/scripts/pio.sh}"  # the PlatformIO wrapper; the self-test puts a fake one here
BY_ID="${KITE_BY_ID_DIR:-/dev/serial/by-id}"   # the self-test puts a directory of its own here
PORT_WAIT_S="${KITE_PORT_WAIT_S:-30}"           # how long a board may be away between two attempts

# A board's /dev/serial/by-id/ name and its device node both change when it moves between the
# application and the bootloader (another USB product, often another node). Its USB serial number
# stays, so a named port is remembered by that, and every attempt looks up where the board is now.
serial=""
if [[ -n "${PLATFORMIO_UPLOAD_PORT:-}" ]]; then
  name="$(basename "$PLATFORMIO_UPLOAD_PORT")"
  if [[ "$PLATFORMIO_UPLOAD_PORT" == "$BY_ID"/* && "$name" =~ _([^_]+)-if[0-9]+$ ]]; then
    serial="${BASH_REMATCH[1]}"
  else
    PLATFORMIO_UPLOAD_PORT="$(realpath "$PLATFORMIO_UPLOAD_PORT")"
  fi
fi

# The device node of the board with that serial number, waiting up to PORT_WAIT_S for it to be back.
port_of_serial() {
  local deadline=$((SECONDS + PORT_WAIT_S)) link
  while ((SECONDS <= deadline)); do
    for link in "$BY_ID"/*_"$1"-if*; do
      [[ -e "$link" ]] && { realpath "$link"; return 0; }
    done
    sleep 0.5
  done
  return 1
}

for ((attempt = 1; attempt <= TRIES; attempt++)); do
  if [[ -n "$serial" ]]; then
    if ! PLATFORMIO_UPLOAD_PORT="$(port_of_serial "$serial")"; then
      echo "upload.sh: no port of the board with serial number $serial appeared within $PORT_WAIT_S s" >&2
      continue
    fi
  fi
  [[ -n "${PLATFORMIO_UPLOAD_PORT:-}" ]] && export PLATFORMIO_UPLOAD_PORT
  output="$("$PIO" run -e "$ENV_NAME" -t upload 2>&1 | tee /dev/stderr)"
  if grep -q "Device programmed" <<<"$output"; then
    exit 0
  fi
  echo "upload.sh: attempt $attempt of $TRIES did not program the device" >&2
done
echo "upload.sh: giving up; with the board attached to WSL2 (usbipd attach --wsl --auto-attach) try again, or double-tap reset and drag the .uf2" >&2
exit 1
