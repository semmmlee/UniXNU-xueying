#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and install the OnePlus Open CoreAudio HAL plug-in (ShengAudio.driver)
# on macOS 27.3 without rebuilding desktop-addon.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${1:-/tmp/xueying-audio-hal}"
TARGET="${2:-arm64e-apple-macos27.0}"
DEST="/Library/Audio/Plug-Ins/HAL/ShengAudio.driver"

python3 "$ROOT/scripts/build-sheng-audio-hal.py" "$OUT" "$TARGET"
echo "Built $OUT/ShengAudio.driver (CDHash in $OUT/trust.json)"

if [ "${INSTALL_AUDIO_HAL:-0}" = "1" ]; then
    sudo mkdir -p /Library/Audio/Plug-Ins/HAL
    sudo rm -rf "$DEST"
    sudo cp -R "$OUT/ShengAudio.driver" "$DEST"
    sudo chown -R root:wheel "$DEST"
    sudo killall coreaudiod || true
    echo "Installed to $DEST and restarted coreaudiod"
else
    echo "To install into macOS:"
    echo "  INSTALL_AUDIO_HAL=1 bash $0 $OUT $TARGET"
fi
