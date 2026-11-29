# Kexts (HeavenlyRadeon)

Порт открытых `amdgpu` kernel modules (Linux) на macOS IOKit:
- `AMDRM` — DRM core, GEM/TTM, command submission
- `AMDAccel` — WindowServer accelerator
- `AMDFB` — display framebuffer
- `AMDAGDC` — display-policy shim

Сборка: `build/accel_build.sh`. Требует Xcode 16.

Лицензия: GPL-2.0 (оригинал), порт — PolyForm Noncommercial.
