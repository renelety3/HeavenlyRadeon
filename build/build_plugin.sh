#!/usr/bin/env bash
# Сборка Metal plugin через clang (без Xcode project).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${2:-$ROOT/build/out/plugin}"
SDK="$(xcrun --sdk macosx --show-sdk-path)"
mkdir -p "$OUT/AMDMTLDriver.bundle/Contents/MacOS"

CFLAGS="-target x86_64-apple-macos15.0 -isysroot $SDK -fobjc-arc -O2 -I$ROOT/src"

if [ -f "$ROOT/plugin/AMDMTLDriver.m" ]; then
    clang $CFLAGS -c "$ROOT/plugin/AMDMTLDriver.m" -o "$OUT/AMDMTLDriver.o"
    clang -target x86_64-apple-macos15.0 -bundle \
        "$OUT/AMDMTLDriver.o" -o "$OUT/AMDMTLDriver.bundle/Contents/MacOS/AMDMTLDriver" \
        -framework Metal -framework Foundation -framework IOKit 2>&1 | tail -5
    echo "plugin built -> $OUT"
else
    echo "no source found, skipping"
fi
