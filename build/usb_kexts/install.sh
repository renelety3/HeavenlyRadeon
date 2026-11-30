#!/usr/bin/env bash
# Установка HeavenlyRadeon на Hackintosh.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build/out"

echo "Installing kexts..."
sudo cp -R "$OUT"/kexts/*.kext /Library/Extensions/ 2>/dev/null || true
echo "Installing Metal plugin..."
sudo mkdir -p /Library/GPUBundles
sudo cp -R "$OUT/plugin/AMDMTLDriver.bundle" /Library/GPUBundles/ 2>/dev/null || true
echo "Installing RADV..."
sudo mkdir -p /Library/GPUBundles/amdradv
sudo cp -R "$OUT/radv/"* /Library/GPUBundles/amdradv/ 2>/dev/null || true

echo "Rebuilding Auxiliary Kernel Collection..."
sudo kmutil create -z --allow-missing-dependencies 2>/dev/null || true

echo "Done. Reboot required."
echo "OpenCore boot-args: amdfb=1 amdaccel=1 amdfbheads=4 agdpmod=pikera -wegtree"
echo "csr-active-config must include 0x0A43"
