#!/usr/bin/env bash
# Copy a UF2 onto a board's bootloader drive and wait until the board has taken it.
#
#   scripts/upload_uf2.sh UF2 DRIVE
#
# DRIVE is the mounted drive of a board in its bootloader (double-tap reset; under WSL2 mount it first, e.g.
# `sudo mount -t drvfs E: /mnt/e`). The bootloader's drive holds an INFO_UF2.TXT; the file is the sign that this
# is one, and the drive going away is the sign that the board has written the image and restarted. The double-tap
# stays a gesture of the person at the board. KITE_DRIVE_WAIT_S bounds the wait (default 30 s).
set -uo pipefail

UF2="${1:?usage: upload_uf2.sh UF2 DRIVE}"
DRIVE="${2:?usage: upload_uf2.sh UF2 DRIVE}"
WAIT_S="${KITE_DRIVE_WAIT_S:-30}"

[[ -f "$UF2" ]] || { echo "upload_uf2.sh: $UF2 does not exist (make loader-uf2 builds it)" >&2; exit 1; }
if [[ ! -f "$DRIVE/INFO_UF2.TXT" ]]; then
  echo "upload_uf2.sh: $DRIVE is not a UF2 bootloader drive (no INFO_UF2.TXT): double-tap the board's reset button and mount the drive that appears" >&2
  exit 1
fi

cp "$UF2" "$DRIVE/" || { echo "upload_uf2.sh: the copy to $DRIVE failed" >&2; exit 1; }
deadline=$((SECONDS + WAIT_S))
while [[ -f "$DRIVE/INFO_UF2.TXT" ]]; do
  if ((SECONDS >= deadline)); then
    echo "upload_uf2.sh: the board did not restart within $WAIT_S s (the drive is still there): check that the file was accepted" >&2
    exit 1
  fi
  sleep 0.5
done
echo "upload_uf2.sh: the board took $(basename "$UF2") and restarted"
