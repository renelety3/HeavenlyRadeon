#!/usr/bin/env bash
# build_plugin.sh — build the Metal plugin AMDMTLDriver.bundle with clang.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${2:-$ROOT/build/out/plugin}"
SDK="$(xcrun --sdk macosx --show-sdk-path)"
mkdir -p "$OUT/AMDMTLDriver.bundle/Contents/MacOS"

CFLAGS="-target x86_64-apple-macos15.0 -isysroot $SDK -fobjc-arc -O2 -I$ROOT/src -I$ROOT/radv"

if [ -f "$ROOT/plugin/AMDMTLDriver.m" ]; then
    # Metal plugin
    clang $CFLAGS -c "$ROOT/plugin/AMDMTLDriver.m" -o "$OUT/AMDMTLDriver.o"

    # Metal-on-RADV bridging: real-C IOKit AMDRM client (radv/radv_macos.c)
    OBJS="$OUT/AMDMTLDriver.o"
    if [ -f "$ROOT/radv/radv_macos.c" ]; then
        clang -target x86_64-apple-macos15.0 -isysroot "$SDK" -O2 \
              -I"$ROOT/radv" -c "$ROOT/radv/radv_macos.c" -o "$OUT/radv_macos.o"
        OBJS="$OBJS $OUT/radv_macos.o"
    fi

    clang -target x86_64-apple-macos15.0 -bundle \
        $OBJS -o "$OUT/AMDMTLDriver.bundle/Contents/MacOS/AMDMTLDriver" \
        -framework Metal -framework Foundation -framework IOKit \
        -framework CoreFoundation 2>&1 | tail -5
    echo "plugin built -> $OUT"
else
    echo "no source found, skipping"
fi
