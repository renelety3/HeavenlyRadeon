#!/usr/bin/env bash
# Сборка RADV (Mesa Vulkan для AMD) с macOS-патчами.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MESA_VER="26.0.0"
MESA_SRC="$ROOT/build/mesa-$MESA_VER"
OUT="$ROOT/build/out/radv"
PATCH="$ROOT/radv/radv-macos.patch"
mkdir -p "$OUT"

if [ ! -d "$MESA_SRC" ]; then
    echo "fetching Mesa $MESA_VER..."
    git clone --depth 1 --branch mesa-$MESA_VER \
        https://gitlab.freedesktop.org/mesa/mesa.git "$MESA_SRC"
fi

cd "$MESA_SRC"
if [ -f "$PATCH" ]; then
    git apply --check "$PATCH" && git apply "$PATCH"
fi

meson setup build-macos \
    -Dvulkan-drivers=amd \
    -Dgallium-drivers= \
    -Dplatforms=macos \
    -Dbuildtype=release \
    -Dprefix="$OUT"
ninja -C build-macos
ninja -C build-macos install

echo "RADV built -> $OUT"
