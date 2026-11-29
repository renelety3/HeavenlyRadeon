#!/usr/bin/env bash
# Быстрая сборка user-space части (без Xcode, Mesa, Rust).
# Требует: clang + Vulkan SDK (MoltenVK) + (опц.) cmake.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
OUT="$ROOT/build_fast"
mkdir -p "$OUT"

VK="${VULKAN_SDK:-}"
if [ -z "$VK" ]; then
    # попытка найти MoltenVK
    for c in /usr/local /opt/homebrew "$HOME/VulkanSDK"/*; do
        if [ -f "$c/lib/libvulkan.dylib" ] || [ -f "$c/lib/libMoltenVK.dylib" ]; then VK="$c"; break; fi
    done
fi

CC="${CC:-clang}"
CFLAGS="-O2 -I$ROOT/src"
if [ -n "$VK" ]; then
    CFLAGS="$CFLAGS -I$VK/include"
    LDFLAGS="-L$VK/lib -lvulkan -Wl,-rpath,$VK/lib"
else
    LDFLAGS="-lvulkan"
fi

$CC $CFLAGS -o "$OUT/heavenly_demo" "$ROOT"/src/heavenly_context.c "$ROOT"/src/heavenly_demo.c $LDFLAGS
echo "Built: $OUT/heavenly_demo"
echo "Run: $OUT/heavenly_demo"
