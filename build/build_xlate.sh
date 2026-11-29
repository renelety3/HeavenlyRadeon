#!/usr/bin/env bash
# Сборка shader-транслятора: Metal AIR -> SPIR-V (на базе metal2vulkan).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/translator/metal2vulkan"
OUT="$ROOT/build/out/translator"
mkdir -p "$OUT"

if [ ! -d "$SRC" ]; then
    echo "metal2vulkan submodule not found; cloning..."
    git clone https://github.com/nullmoth/metal2vulkan.git "$SRC" 2>/dev/null || \
        git clone https://github.com/laanwj/metal2vulkan.git "$SRC"
fi

cd "$SRC"
cargo build --release --features serde
cp target/release/libmetal2vulkan.dylib "$OUT/libamdrad_translate.dylib" 2>/dev/null || \
    cp target/release/metal2vulkan "$OUT/metal2vulkan"

echo "translator built -> $OUT"
