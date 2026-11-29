# Sleep/Wake (HeavenlyRadeon)

iGPU Radeon 610M разделяет память с системой. При sleep:
- GTT (системная память) сохраняется ОС.
- VRAM (carveout) — на iGPU минимален, но display state сбрасывается.

Требуется корректная обработка в AMDRM: сохранить/восстановить DCN (display)
state и перезапустить GFX ring. Опциональный boot-arg `-amdnopm` отключает
power management (как у NullMoth `-nvrmnopm`).
