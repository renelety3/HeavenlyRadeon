#!/usr/bin/env bash
# HeavenlyRadeon — полная сборка + установка (запускать на Hackintosh/macOS, не на Windows).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

echo "=== 1. kexts ==="
bash "$ROOT/build/accel_build.sh" kexts "$ROOT/build/out/kexts"

echo "=== 2. firmware ==="
bash "$ROOT/package/fw_fetch.sh" || echo "firmware fetch failed; continuing"

echo "=== 3. RADV ==="
bash "$ROOT/build/build_radv.sh" || echo "RADV build failed; continuing"

echo "=== 4. Metal plugin ==="
RELEASE=1 bash "$ROOT/build/build_plugin.sh" || echo "plugin build failed; continuing"

echo "=== 5. install ==="
bash "$ROOT/package/install.sh" || true

echo "DONE. Reboot required."
