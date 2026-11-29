#!/usr/bin/env bash
# Загрузка firmware AMD для Radeon 610M (linux-firmware).
set -euo pipefail
DEST="/Library/Radeon610M/fw/amdgpu"
mkdir -p "$DEST"
echo "Fetching amdgpu firmware into $DEST (stub)..."
# Реально: wget/curl из git.kernel.org linux-firmware
echo "Done (stub)."
