#!/usr/bin/env bash
# Сборка kernel extensions через clang (без Xcode project).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${2:-$ROOT/build/out/kexts}"
SRC="$ROOT/kexts"
SDK="$(xcrun --sdk macosx --show-sdk-path)"
mkdir -p "$OUT"

CFLAGS="-target x86_64-apple-macos15.0 -isysroot $SDK -I$SDK/System/Library/Frameworks/Kernel.framework/Headers -I$SDK/System/Library/Frameworks/Kernel.framework/Headers/IOKit -I$SDK/System/Library/Frameworks/IOKit.framework/Headers -Wall -Wno-deprecated-declarations -Wno-inconsistent-missing-override -O2 -DKERNEL -DKERNEL_PRIVATE -D__KERNEL__ -I$ROOT/kexts -std=c++17 -fno-rtti -fno-exceptions"

for kext in AMDRM; do
    if [ -d "$SRC/$kext" ]; then
        echo "building $kext..."
        mkdir -p "$OUT/$kext.kext/Contents/MacOS"
        rm -f "$OUT/$kext.o"
        for f in "$SRC/$kext"/*.cpp; do
            [ -f "$f" ] || continue
            clang++ $CFLAGS -c "$f" -o "$OUT/$kext.o" 2>&1 | tail -20
        done
        if [ -f "$OUT/$kext.o" ]; then
            clang++ -target x86_64-apple-macos15.0 -bundle -Wl,-kext \
                "$OUT/$kext.o" -o "$OUT/$kext.kext/Contents/MacOS/$kext" \
                -framework IOKit 2>&1 | tail -20
            ls -la "$OUT/$kext.kext/Contents/MacOS/" || true
        fi
        if [ -f "$SRC/$kext/Info.plist" ]; then
            cp "$SRC/$kext/Info.plist" "$OUT/$kext.kext/Contents/Info.plist"
        fi
        echo "$kext built"
    fi
done

echo "kexts built -> $OUT"
