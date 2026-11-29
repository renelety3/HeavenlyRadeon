#!/usr/bin/env bash
# Сборка Metal driver plugin (AMDMTLDriver.bundle).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build/out/plugin"
mkdir -p "$OUT"

xcodebuild -project "$ROOT/plugin/AMDMTLDriver.xcodeproj" \
    -configuration "${RELEASE:+Release}" \
    -configuration "${RELEASE:-Debug}" \
    -arch x86_64 \
    SYMROOT="$OUT" 2>&1 | tail -10

echo "plugin built -> $OUT"
