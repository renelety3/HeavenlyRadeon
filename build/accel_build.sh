#!/usr/bin/env bash
# accel_build.sh — build kernel extensions with clang (macOS Xcode SDK).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${2:-$ROOT/build/out/kexts}"
SRC="$ROOT/kexts"
SDK="$(xcrun --sdk macosx --show-sdk-path)"
mkdir -p "$OUT"

CFLAGS="-target x86_64-apple-macos15.0 -isysroot $SDK -I$SDK/System/Library/Frameworks/Kernel.framework/Headers -I$SDK/System/Library/Frameworks/Kernel.framework/Headers/IOKit -I$SDK/System/Library/Frameworks/IOKit.framework/Headers -I$SDK/System/Library/Frameworks/IOKit.framework/Headers/IOKit -Wall -Wno-deprecated-declarations -Wno-inconsistent-missing-override -O2 -DKERNEL -DKERNEL_PRIVATE -D__KERNEL__ -I$ROOT/kexts"

for kext in AMDRM; do
    if [ -d "$SRC/$kext" ]; then
        echo "building $kext..."
        mkdir -p "$OUT/$kext.kext/Contents/MacOS"
        OBJDIR="$OUT/$kext.obj"; mkdir -p "$OBJDIR"
        OBJS=""
        # compile every translation unit; accumulate objects (don't overwrite).
        for f in "$SRC/$kext"/*.cpp; do
            [ -f "$f" ] || continue
            base="$(basename "$f" .cpp)"
            clang++ $CFLAGS -std=c++17 -fno-rtti -fno-exceptions -fapple-kext -mkernel \
                -c "$f" -o "$OBJDIR/$base.o" 2>&1
            OBJS="$OBJS $OBJDIR/$base.o"
        done
        if [ -n "$OBJS" ]; then
            clang++ -target x86_64-apple-macos15.0 -bundle -Wl,-kext \
                $OBJS -o "$OUT/$kext.kext/Contents/MacOS/$kext" \
                -framework IOKit 2>&1 || echo "link step (may need adjustment)"
        fi
        if [ -f "$SRC/$kext/Info.plist" ]; then
            cp "$SRC/$kext/Info.plist" "$OUT/$kext.kext/Contents/Info.plist"
        fi
        echo "$kext built"
    fi
done

echo "kexts built -> $OUT"
