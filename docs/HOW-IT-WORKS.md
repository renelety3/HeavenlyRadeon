# Как это работает

## Поток кадра

1. Приложение вызывает Metal API (draw/dispatch).
2. `AMDMTLDriver.bundle` (plugin/) принимает команды, формирует command buffer.
3. Шейдеры (Metal AIR) переводятся в SPIR-V через `libamdrad_translate.dylib`
   (translator/, на базе metal2vulkan).
4. SPIR-V передаётся в RADV (Mesa Vulkan для AMD, `radv/`), который компилирует
   в GCN/RDNA ISA через ACO.
5. RADV отправляет команды в kernel extensions (`kexts/`, порт `amdgpu`),
   которые управляют GPU (MMIO, command rings, VRAM/GTT).
6. GPU исполняет команды, результат — во framebuffer, который WindowServer
   композитит через `AMDAccel`.

## Компоненты

### kexts/ (kernel side)
Порт открытых `amdgpu` kernel modules Linux на macOS (IOKit). Эквивалент
NVRM/NVAccel/NVRMFB/NVRMAGDC у NullMoth:
- `AMDRM` — DRM core, GEM/TTM memory manager, command submission
- `AMDAccel` — WindowServer accelerator
- `AMDFB` — display framebuffer (KMS → macOS display policy)
- `AMDAGDC` — display-policy shim

### plugin/ (user side)
Metal driver plugin, загружаемый WindowServer. Экспортирует `MTLDevice`,
`MTLCommandQueue`, `MTLRenderPipelineState` и т.д. Внутри использует RADV.

### translator/
Обёртка над `metal2vulkan` (Rust). Переводит Metal AIR (LLVM bitcode) в
Vulkan 1.2 SPIR-V. Переиспользуется без изменений (LGPL).

### radv/
Mesa RADV с патчами для macOS (MoltenVK-style, но напрямую через kexts).
Патч-цепочка на Mesa 26.x, аналог `nvk/nvk-macos.patch`.

## Ограничения

- Только user-space + kexts под macOS 26 (SIP ослаблен, OpenCore).
- ROCm/HIP не поддерживается.
- Производительность ограничена RADV/ACO на RDNA2.
- Sleep/wake требует отдельной обработки (см. docs/SLEEP-WAKE.md).

## PCI / идентификация

- Vendor: `0x1002` (AMD)
- Device: `0x1681` (Radeon 610M, Phoenix2)
- GFX: 10.3.6 (RDNA2)
- VRAM: shared (GTT, системная память) — iGPU
