#!/usr/bin/env bash
# Сборка kernel extensions (AMDRM/AMDAccel/AMDFB/AMDAGDC).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${1:?source dir}"
OUT="${2:?output dir}"
mkdir -p "$OUT/15" "$OUT/26"

for kext in AMDRM AMDAccel AMDFB AMDAGDC; do
    if [ -d "$ROOT/kexts/$kext" ]; then
        echo "building $kext..."
        xcodebuild -project "$ROOT/kexts/$kext/$kext.xcodeproj" \
            -configuration Release \
            -arch x86_64 \
            SYMROOT="$OUT" 2>&1 | tail -5
    fi
done

echo "kexts built -> $OUT"
