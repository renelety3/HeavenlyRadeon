# HeavenlyRadeon — Radeon 610M Driver for macOS 26 (Linux amdgpu → macOS via Vulkan)

> 🇷🇺 Русский | 🇬🇧 [English](README.en.md)

Открытый Metal-драйвер для **AMD Radeon 610M** (iGPU Ryzen 7000, RDNA2 / gfx1036)
на **macOS 26 Tahoe** (x86_64). Архитектура повторяет подход [NullMoth NVIDIA
driver](https://github.com/nullmoth/nvidia-macos-driver): kernel extensions на
базе открытых `amdgpu` kernel modules, Metal plugin, транслятор шейдеров
Metal AIR → SPIR-V и Vulkan backend (RADV / Mesa) поверх Metal.

## Как это работает

```
Metal app ─► AMDMTLDriver.bundle ─► translator (Apple AIR → SPIR-V) ─► RADV (Mesa Vulkan + ACO) ─► kexts (amdgpu) ─► GPU
```

| Компонент | Путь | Источник |
| --- | --- | --- |
| Metal driver plugin | `/Library/GPUBundles/AMDMTLDriver.bundle` | `plugin/` |
| Shader translator | внутри плагина (`libamdrad_translate.dylib`) | `translator/` (LGPL-3.0, на базе metal2vulkan) |
| Vulkan backend (RADV) | `/Library/GPUBundles/amdradv/` | `radv/radv-macos.patch` + цепочка в `build/build_radv.sh` на Mesa 26.x |
| Kernel extensions | `/Library/Extensions/AMDRM, AMDAccel, AMDFB, AMDAGDC` | `kexts/` (порт `amdgpu` open kernel modules) |
| GPU firmware | `/Library/Radeon610M/fw/amdgpu/...` | AMD, неизменённый; забирается `package/fw_fetch.sh` |

## Поддерживаемое железо

- GPU: AMD Radeon 610M (gfx1036), PCI `1002:1681` (Phoenix2)
- macOS: 26 Tahoe, x86_64 (Hackintosh / OpenCore)
- Metal: Metal 3 (argument buffers tier 2, ray tracing, mesh shaders, MPS, MetalFX)
- Также: OpenGL (через Apple GL-on-Metal), OpenCL, Core Image, Core ML

## Требования к сборке

- macOS 26, Xcode 16+, Rust (stable), Meson/Ninja
- Исходники `amdgpu` kernel modules (Linux, GPL) — только для интерфейсов, код не включается
- Mesa 26.x (RADV) + патч-цепочка `radv/radv-macos.patch`
- `llvm-dis`, `spirv-val`

## Быстрый режим (без Xcode)

Если у вас нет Xcode/VM — соберите только user-space часть через MoltenVK:

```bash
# Требует: clang + Vulkan SDK (MoltenVK)
./build_fast.sh
./build_fast/heavenly_demo
```

Это проверяет наличие Vulkan-устройства и печатает информацию о GPU.
Полный драйвер (kexts/plugin) — через GitHub Actions (.github/workflows/build.yml).

## Установка

См. `docs/INSTALL.md`. Требуются OpenCore boot-args и SIP-биты (как у NullMoth, но
для AMD: `amdfb=1 amdaccel=1`).

## Hackintosh: графическое ускорение на Radeon 610M

1. Соберите kext через GitHub Actions (`.github/workflows/build.yml`) или локально с Xcode.
2. Положите `HeavenlyRadeon.kext` в `EFI/OC/Kexts/`.
3. Добавьте `Lilu.kext` и `WhateverGreen.kext` (порядок: Lilu → WhateverGreen → HeavenlyRadeon).
4. Настройте OpenCore по `docs/OPENCORE.md`.
5. Перезагрузка → проверка: `system_profiler SPDisplaysDataType` должен показать Metal: Supported.

Если не работает — попробуйте NootedRed (поддержка AMD iGPU, Phoenix частично).

- `plugin/`, `kexts/`, `build/`, `package/`: PolyForm Noncommercial 1.0.0
- `translator/`: LGPL-3.0-or-later (на базе metal2vulkan)
- `radv/`: изменения Mesa (MIT)
- Firmware: лицензия AMD redistributable

См. `NOTICE` для third-party credits.

---

# HeavenlyRadeon — Radeon 610M Driver for macOS 26 (Linux amdgpu → macOS via Vulkan)

> 🇷🇺 [Русский](README.md) | 🇬🇧 English

Open-source Metal driver for **AMD Radeon 610M** (Ryzen 7000 iGPU, RDNA2 / gfx1036)
on **macOS 26 Tahoe** (x86_64). Architecture mirrors the
[NullMoth NVIDIA driver](https://github.com/nullmoth/nvidia-macos-driver): kernel
extensions based on the open `amdgpu` kernel modules, a Metal plugin, a shader
translator (Metal AIR → SPIR-V) and a Vulkan backend (RADV / Mesa) on top of Metal.

## How it works

```
Metal app ─► AMDMTLDriver.bundle ─► translator (Apple AIR → SPIR-V) ─► RADV (Mesa Vulkan + ACO) ─► kexts (amdgpu) ─► GPU
```

| Component | Path | Source |
| --- | --- | --- |
| Metal driver plugin | `/Library/GPUBundles/AMDMTLDriver.bundle` | `plugin/` |
| Shader translator | inside the plugin (`libamdrad_translate.dylib`) | `translator/` (LGPL-3.0, based on metal2vulkan) |
| Vulkan backend (RADV) | `/Library/GPUBundles/amdradv/` | `radv/radv-macos.patch` + chain in `build/build_radv.sh` on Mesa 26.x |
| Kernel extensions | `/Library/Extensions/AMDRM, AMDAccel, AMDFB, AMDAGDC` | `kexts/` (port of `amdgpu` open kernel modules) |
| GPU firmware | `/Library/Radeon610M/fw/amdgpu/...` | AMD, unmodified; fetched by `package/fw_fetch.sh` |

## Supported hardware

- GPU: AMD Radeon 610M (gfx1036), PCI `1002:1681` (Phoenix2)
- macOS: 26 Tahoe, x86_64 (Hackintosh / OpenCore)
- Metal: Metal 3 (argument buffers tier 2, ray tracing, mesh shaders, MPS, MetalFX)
- Also: OpenGL (via Apple GL-on-Metal), OpenCL, Core Image, Core ML

## Build requirements

- macOS 26, Xcode 16+, Rust (stable), Meson/Ninja
- `amdgpu` kernel module sources (Linux, GPL) — interfaces only, code not included
- Mesa 26.x (RADV) + patch chain `radv/radv-macos.patch`
- `llvm-dis`, `spirv-val`

## Fast mode (no Xcode)

If you have no Xcode/VM — build only the user-space part via MoltenVK:

```bash
# Requires: clang + Vulkan SDK (MoltenVK)
./build_fast.sh
./build_fast/heavenly_demo
```

This checks for a Vulkan device and prints GPU info.
Full driver (kexts/plugin) — via GitHub Actions (.github/workflows/build.yml).

## Install

See `docs/INSTALL.md`. Requires OpenCore boot-args and SIP bits (like NullMoth,
but AMD: `amdfb=1 amdaccel=1`).

## Hackintosh: GPU acceleration on Radeon 610M

1. Build the kext via GitHub Actions (`.github/workflows/build.yml`) or locally with Xcode.
2. Put `HeavenlyRadeon.kext` in `EFI/OC/Kexts/`.
3. Add `Lilu.kext` and `WhateverGreen.kext` (order: Lilu → WhateverGreen → HeavenlyRadeon).
4. Configure OpenCore per `docs/OPENCORE.md`.
5. Reboot → verify: `system_profiler SPDisplaysDataType` should show Metal: Supported.

If it doesn't work — try NootedRed (AMD iGPU support, Phoenix partial).

- `plugin/`, `kexts/`, `build/`, `package/`: PolyForm Noncommercial 1.0.0
- `translator/`: LGPL-3.0-or-later (based on metal2vulkan)
- `radv/`: Mesa changes (MIT)
- Firmware: AMD redistributable license

See `NOTICE` for third-party credits.
