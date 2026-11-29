# OpenCore настройки для HeavenlyRadeon (Hackintosh, Radeon 610M)

## Kernel > Add (порядок важен)
1. `Lilu.kext`
2. `WhateverGreen.kext`
3. `HeavenlyRadeon.kext` (наш плагин, или NootedRed как альтернатива)

## NVRAM > Add > 7C436110-AB2A-4BBB-A880-FE41995C9F82
- `csr-active-config`: `<03080000>` (или `<430A0000>` если нужны root patches)
- `boot-args`: `agdpmod=pikera -wegtree -rad4200` (для AMD iGPU)

## DeviceProperties
Добавить для iGPU (GFX0):
```
PciRoot(0x0)/Pci(0x2,0x0)
  AAPL,ig-platform-id: <data> (зависит от SMBIOS)
  device-id: <81160000> (0x1681 little-endian)
```

## SMBIOS
Рекомендуется: `MacBookPro16,3` или `iMac20,1` (с iGPU).

## Альтернатива
Если HeavenlyRadeon не работает — попробуйте [NootedRed](https://github.com/ChefKissInc/NootedRed)
(поддержка Renoir/Cezanne; Phoenix может быть частичной).
