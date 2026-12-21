#!/usr/bin/env bash
# Build this fork's repeater firmware and copy it to out/ under board names.
#
#   bin/build-repeaters.sh                 # both boards
#   bin/build-repeaters.sh heltec-v4       # one board
#   bin/build-repeaters.sh rak3401-1w
#
# Unlike build.sh, this does not override FIRMWARE_VERSION, so `ver` on the
# node prints the version from examples/simple_repeater/MyMesh.h and the
# compiler's build date, e.g. "1.19 acl lowbat (Dec 21 2026)".
#
# Output (VER = that version with spaces as dashes, SHA = short commit):
#   heltec-v4-repeater-VER-SHA.bin          app image (update / OTA, flash at 0x10000)
#   heltec-v4-repeater-VER-SHA-merged.bin   full image for a fresh install (flash at 0x0)
#   rak3401-1w-repeater-VER-SHA-ota.zip     nRF DFU package (OTA / adafruit-nrfutil)
#   rak3401-1w-repeater-VER-SHA.uf2         drag-and-drop in the UF2 bootloader
set -euo pipefail

cd "$(dirname "$0")/.."
PIO="${PIO:-pio}"

VERSION=$(sed -n 's/^ *#define FIRMWARE_VERSION *"\(.*\)".*/\1/p' examples/simple_repeater/MyMesh.h | head -1)
[ -n "$VERSION" ] || { echo "FIRMWARE_VERSION not found in examples/simple_repeater/MyMesh.h" >&2; exit 1; }
SHA=$(git rev-parse --short=8 HEAD)
DIRTY=""
git diff --quiet HEAD -- || DIRTY="-dirty"
TAG="${VERSION// /-}-${SHA}${DIRTY}"

mkdir -p out

build_heltec_v4() {
  local env=heltec_v4_repeater name="heltec-v4-repeater-${TAG}"
  "$PIO" run -e "$env"
  "$PIO" run -e "$env" -t mergebin
  cp ".pio/build/$env/firmware.bin" "out/${name}.bin"
  cp ".pio/build/$env/firmware-merged.bin" "out/${name}-merged.bin"
}

build_rak3401_1w() {
  local env=RAK_3401_repeater name="rak3401-1w-repeater-${TAG}"
  "$PIO" run -e "$env"
  python3 bin/uf2conv/uf2conv.py ".pio/build/$env/firmware.hex" -c -o ".pio/build/$env/firmware.uf2" -f 0xADA52840
  cp ".pio/build/$env/firmware.zip" "out/${name}-ota.zip"
  cp ".pio/build/$env/firmware.uf2" "out/${name}.uf2"
}

boards=("$@")
[ ${#boards[@]} -gt 0 ] || boards=(heltec-v4 rak3401-1w)
for b in "${boards[@]}"; do
  case "$b" in
    heltec-v4)  build_heltec_v4 ;;
    rak3401-1w) build_rak3401_1w ;;
    *) echo "unknown board '$b' (heltec-v4, rak3401-1w)" >&2; exit 1 ;;
  esac
done

echo "version: $VERSION"
ls -l out/ | grep -- "-${TAG}"
