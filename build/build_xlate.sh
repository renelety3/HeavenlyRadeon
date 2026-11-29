#!/usr/bin/env bash
# Сборка shader-транслятора: Metal AIR -> SPIR-V (на базе metal2vulkan).
# Если submodule metal2vulkan отсутствует — пропускаем (translator опционален).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/translator/metal2vulkan"
OUT="$ROOT/build/out/translator"
mkdir -p "$OUT"

if [ ! -d "$SRC" ]; then
    echo "metal2vulkan not found; skipping translator (optional)"
    echo "add metal2vulkan as submodule at translator/metal2vulkan to enable"
    exit 0
fi

cd "$SRC"
cargo build --release --features serde 2>&1 | tail -5
cp target/release/libmetal2vulkan.dylib "$OUT/libamdrad_translate.dylib" 2>/dev/null || true
cp target/release/metal2vulkan "$OUT/metal2vulkan" 2>/dev/null || true
echo "translator built -> $OUT"
