# Translator (HeavenlyRadeon)

Обёртка над [metal2vulkan](https://github.com/nullmoth/metal2vulkan) (LGPL-3.0):
перевод Metal AIR (LLVM bitcode) → Vulkan 1.2 SPIR-V.

- `wrapper.c` — C ABI для plugin.
- `metal2vulkan/` — submodule (Rust), клонируется `build/build_xlate.sh`.

Лицензия: LGPL-3.0-or-later.
