# Установка HeavenlyRadeon

## Требования OpenCore

- `boot-args`: `amdfb=1 amdaccel=1 amdfbheads=4 -amdkmsnosmooth amfi_get_out_of_my_way=0x1 amfi=0x80 ipc_control_port_options=0`
- `csr-active-config`: `<430A0000>`
- `Misc > Security > SecureBootModel`: `Disabled`
- `Lilu.kext` и `AMFIPass.kext` в `Kernel > Add`
- BIOS: Above 4G Decoding ON, CSM OFF
- SMBIOS: модель с iGPU (например `MacBookPro16,3` или `iMacPro1,1`)

## Установка

```bash
tar -xzf heavenlyradeon-*.tar.gz && cd pkgroot
shasum -a 256 -c SHA256SUMS
sudo ./install.sh
sudo shutdown -r now
```

## Проверка

```bash
kmutil showloaded --list-only | grep heavenly
system_profiler SPDisplaysDataType | head -20
```
