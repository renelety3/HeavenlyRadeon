/* radv_macos.h
 *
 * macOS-specific RADV hooks backed by the HeavenlyRadeon "AMDRM" IOKit kext
 * (AMD Radeon 610M, gfx1036, PCI 1002:1681).
 *
 * Real C (no C++), buildable with clang + macOS SDK + IOKit.framework.
 * On non-Apple platforms every entry point is a safe no-op returning error.
 *
 * Kext selectors (matching kexts/AMDRM/AMDRM.h):
 *   kAMDRMSelectorAllocBO   0   scalarIn{size,flags}      -> scalarOut[5] / struct
 *   kAMDRMSelectorFreeBO    1   scalarIn{handle}
 *   kAMDRMSelectorMapBO     2   scalarIn{handle}          -> scalarOut{cpu,size,handle}
 *   kAMDRMSelectorSubmitIB  3   structInput AMDRMSubmitIB
 *   kAMDRMSelectorWaitFence 4   structInput+Output AMDRMWaitFence
 *   kAMDRMSelectorGetInfo   5                            -> structOutput AMDRMInfo
 * calls go through IOConnectCallScalarMethod / IOConnectCallStructMethod.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- shared ABI (matching kexts/AMDRM/AMDRM.h layouts exactly) ---- */

typedef struct AMDRMBODesc {
    uint64_t handle;
    uint64_t size;
    uint64_t gpuAddr;
    uint64_t cpuAddr;
    uint64_t physAddr;
    uint32_t flags;
    uint32_t reserved;
} AMDRMBODesc;

typedef struct AMDRMSubmitIB {
    uint64_t ibGPUAddr;     /* GPU VA of indirect buffer */
    uint32_t ibSizeDWORDs;  /* size in dwords */
    uint32_t vmid;          /* VMID (usually 0) */
    uint64_t fenceAddr;     /* GPU VA to write fence to; 0 = no fence */
    uint32_t fenceValue;    /* value to write on completion */
    uint32_t reserved;
} AMDRMSubmitIB;

typedef struct AMDRMWaitFence {
    uint64_t fenceAddr;     /* GPU VA; 0 = use last submitted fence */
    uint64_t value;         /* value to wait for */
    uint32_t timeoutMs;     /* 0 = infinite */
    uint32_t reserved;
    uint64_t completed;     /* out: observed value */
    uint32_t signaled;      /* out */
    uint32_t reserved2;
} AMDRMWaitFence;

typedef struct AMDRMInfo {
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t revisionID;
    uint32_t gfxIPMajor;
    uint32_t gfxIPMinor;
    uint32_t gfxIPRevision;
    uint32_t gfxIPVersion;
    uint32_t isIGPU;
    uint32_t hasVRAM;
    uint32_t reserved0;
    uint64_t vramSize;
    uint64_t gttSize;
    uint64_t gartSize;
    uint64_t mmioSize;
    uint64_t ringGPUAddr;
    uint64_t ringPhys;
    uint32_t ringSizeBytes;
    uint32_t ringDWORDs;
    uint32_t ringWptr;
    uint32_t ringRptr;
    uint32_t numBO;
    uint32_t numConnectors;
    uint32_t pspReady;
    uint32_t smuReady;
    uint32_t dcnReady;
    uint32_t reserved1;
    uint32_t reserved2;
    uint32_t reserved3;
} AMDRMInfo;

/* kAMDRMSelector* (matching kexts/AMDRM/AMDRM.h) */
#define kAMDRMSelectorAllocBO   0u
#define kAMDRMSelectorFreeBO    1u
#define kAMDRMSelectorMapBO     2u
#define kAMDRMSelectorSubmitIB  3u
#define kAMDRMSelectorWaitFence 4u
#define kAMDRMSelectorGetInfo   5u

/* kAMDRMMemoryType* (matching kexts/AMDRM/AMDRM.h) */
#define kAMDRMMemoryTypeBO      1u
#define kAMDRMMemoryTypeRing    2u
#define kAMDRMMemoryTypeGART    3u
#define kAMDRMMemoryTypeFence   4u
#define kAMDRMMemoryTypeMMIO    5u

/* kAMDRMBOFlags* (matching kexts/AMDRM/AMDRM.h) */
#define kAMDRMBOCpuVisible    (1u << 0)
#define kAMDRMBOGpuVisible    (1u << 1)
#define kAMDRMBOPinned        (1u << 2)
#define kAMDRMBOWriteable     (1u << 3)
#define kAMDRMBOCacheable     (1u << 4)
#define kAMDRMBOCoherent      (1u << 5)
#define kAMDRMBOContiguous    (1u << 6)
#define kAMDRMBOShareable     (1u << 7)
#define kAMDRMBORing          (1u << 8)
#define kAMDRMBOFence         (1u << 9)
#define kAMDRMBOGART          (1u << 10)

/* ---- connection ---- */
int  radv_macos_amdrm_connect(void);
void radv_macos_amdrm_disconnect(void);
bool radv_macos_amdrm_connected(void);

/* ---- kAMDRMSelector* operations (0 on success, nonzero error) ---- */
int radv_macos_allocBO(uint64_t size, uint32_t flags, AMDRMBODesc *out);   /* kAMDRMSelectorAllocBO */
int radv_macos_freeBO(uint64_t handle);                                    /* kAMDRMSelectorFreeBO */
int radv_macos_mapBO(uint64_t handle, void **cpuAddr, uint64_t *size, void **mapOut); /* kAMDRMSelectorMapBO */
int radv_macos_unmapBO(void *mappedAddr, uint64_t size, uint32_t memType);
int radv_macos_submitIB(const AMDRMSubmitIB *submit);                      /* kAMDRMSelectorSubmitIB */
int radv_macos_waitFence(AMDRMWaitFence *wf);                              /* kAMDRMSelectorWaitFence */
int radv_macos_getInfo(AMDRMInfo *info);                                   /* kAMDRMSelectorGetInfo */

/* ---- requirement-named C ABI aliases (same as radv_macos_* above) ---- */
int allocBO(uint64_t size, uint32_t flags, AMDRMBODesc *out);
int freeBO(uint64_t handle);
int mapBO(uint64_t handle, void **cpuAddr, uint64_t *size, void **mapOut);
int submitIB(const AMDRMSubmitIB *submit);
int waitFence(AMDRMWaitFence *wf);
int getInfo(AMDRMInfo *info);

/* ---- Metal-on-RADV bridging ----
 * Map a Metal buffer to an AMDRM buffer object; expose CPU+GPU address;
 * submit a PM4 command buffer (indirect buffer) on the AMDRM GFX ring.
 * These are C so any Metal plugin can link them; no Metal types leak in. */
typedef struct HRMetalBuffer {
    uint64_t handle;     /* AMDRM BO handle */
    uint64_t size;       /* byte size */
    uint64_t gpuAddr;    /* GPU VA */
    void    *cpuAddr;    /* mapped CPU address (NULL if not mapped) */
    uint32_t flags;      /* kAMDRMBO* */
    uint32_t reserved;
} HRMetalBuffer;

/* allocate + map a buffer object for Metal; returns 0 on success. */
int  hr_metal_buffer_create(uint64_t size, uint32_t flags, HRMetalBuffer *out);
/* free a Metal-backed buffer object. */
int  hr_metal_buffer_destroy(HRMetalBuffer *buf);
/* submit a PM4 indirect buffer (dword count) for a Metal command buffer. */
int  hr_metal_submit_command_buffer(HRMetalBuffer *buf, uint32_t ibSizeDWORDs,
                                    uint64_t fenceAddr, uint32_t fenceValue);
/* wait for a fence (GPU VA) value. */
int  hr_metal_wait_fence(uint64_t fenceAddr, uint64_t value, uint32_t timeoutMs,
                         uint64_t *completed, uint32_t *signaled);

/* ---- original HeavenlyRadeon RADV API (kept; not removed) ---- */
bool radv_macos_init(void);
void radv_macos_teardown(void);
int  radv_macos_open_device(uint32_t pci_dev, void **out_handle);
void radv_macos_close_device(void *handle);
int  radv_macos_submit_command_buffer(void *handle, const void *cs, size_t size);

#ifdef __cplusplus
}
#endif
