# HeavenlyRadeon — Radeon 610M Driver for macOS 26 (Linux amdgpu → macOS via Vulkan)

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

## License

- `plugin/`, `kexts/`, `build/`, `package/`: PolyForm Noncommercial 1.0.0
- `translator/`: LGPL-3.0-or-later (based on metal2vulkan)
- `radv/`: Mesa changes (MIT)
- Firmware: AMD redistributable license

See `NOTICE` for third-party credits.
