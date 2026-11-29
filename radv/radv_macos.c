/* radv_macos.c РІР‚вЂќ macOS-specific RADV hooks backed by the AMDRM kext.
 *
 * Full user-space IOKit implementation talking to the HeavenlyRadeon "AMDRM"
 * kernel extension on AMD Radeon 610M (gfx1036, PCI 1002:1681).
 *
 *   IOServiceMatching("AMDRM")  -> find kernel service
 *   IOServiceOpen               -> open IOUserClient
 *   IOConnectCallStructMethod   -> kAMDRMSelector* external methods
 *
 * Operations (kAMDRMSelector* matching kexts/AMDRM/AMDRM.h):
 *   kAMDRMSelectorAllocBO   (0)  allocBO
 *   kAMDRMSelectorFreeBO    (1)  freeBO
 *   kAMDRMSelectorMapBO     (2)  mapBO
 *   kAMDRMSelectorSubmitIB  (3)  submitIB
 *   kAMDRMSelectorWaitFence (4)  waitFence
 *   kAMDRMSelectorGetInfo   (5)  getInfo
 *
 * Real C, buildable with clang + macOS SDK + IOKit.framework:
 *   clang -c radv_macos.c -o radv_macos.o \
 *     -isysroot "$(xcrun --sdk macosx --show-sdk-path)" -framework IOKit
 *
 * On non-Apple platforms this file still compiles (stubs return error).
 */

#include <stddef.h>
#include "radv_macos.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

/* ======================================================================= */
/* kAMDRMSelector* matching kexts/AMDRM/AMDRM.h                             */
/* (user-space cannot include the kext header; values mirror it exactly.)    */
/* ======================================================================= */

enum {
    kAMDRMSelectorAllocBO   = 0,
    kAMDRMSelectorFreeBO    = 1,
    kAMDRMSelectorMapBO     = 2,
    kAMDRMSelectorSubmitIB  = 3,
    kAMDRMSelectorWaitFence = 4,
    kAMDRMSelectorGetInfo   = 5
};

/* AMDRMMemoryType (matching AMDRM.h) */
enum {
    kAMDRMMemoryTypeBO        = 1,
    kAMDRMMemoryTypeRing      = 2,
    kAMDRMMemoryTypeGART      = 3,
    kAMDRMMemoryTypeFence     = 4,
    kAMDRMMemoryTypeMMIO      = 5
};

/* AMDRMBOFlags (matching AMDRM.h) */
enum {
    kAMDRMBOCpuVisible   = 1u << 0,
    kAMDRMBOGpuVisible   = 1u << 1,
    kAMDRMBOPinned       = 1u << 2,
    kAMDRMBOWriteable    = 1u << 3,
    kAMDRMBOCacheable    = 1u << 4,
    kAMDRMBOCoherent     = 1u << 5,
    kAMDRMBOContiguous   = 1u << 6,
    kAMDRMBOShareable    = 1u << 7,
    kAMDRMBORing         = 1u << 8,
    kAMDRMBOFence        = 1u << 9,
    kAMDRMBOGART         = 1u << 10
};

/* ---- shared ABI structs (matching kexts/AMDRM/AMDRM.h layouts) ---- */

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

/* allocBO input (struct form). */
typedef struct AMDRMBOAllocIn {
    uint64_t size;
    uint32_t flags;
    uint32_t reserved;
} AMDRMBOAllocIn;

/* ======================================================================= */
/* IOKit platform glue                                                      */
/* ======================================================================= */

#if defined(__APPLE__)

#include <IOKit/IOKitLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOReturn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <mach/mach_types.h>

/* memory-mapping option */
#ifndef kIOMapAnywhere
#define kIOMapAnywhere 0x00000001
#endif

#define HR_IOKIT 1
#else
#define HR_IOKIT 0
#endif

#ifndef kIOReturnSuccess
#define kIOReturnSuccess 0
#endif

/* ======================================================================= */
/* Connection state                                                         */
/* ======================================================================= */

#if HR_IOKIT
typedef struct AMDRMConnection {
    io_service_t  service;
    io_connect_t  connect;
    bool          open;
} AMDRMConnection;

static AMDRMConnection g_amdrm = { IO_OBJECT_NULL, IO_OBJECT_NULL, false };
#endif

/* ======================================================================= */
/* IOConnectCallStructMethod wrapper (+ scalar fallback)                    */
/* ======================================================================= */

static int amdrm_call_struct(uint32_t selector,
                             const void *input, size_t inputSize,
                             void *output, size_t outputSize)
{
#if HR_IOKIT
    if (!g_amdrm.open || g_amdrm.connect == IO_OBJECT_NULL) return -1;
    size_t outSize = outputSize;
    kern_return_t kr = IOConnectCallStructMethod(g_amdrm.connect,
                                                 selector,
                                                 input, inputSize,
                                                 output, output ? &outSize : NULL);
    return (kr == kIOReturnSuccess) ? 0 : (int)kr;
#else
    (void)selector; (void)input; (void)inputSize; (void)output; (void)outputSize;
    return -1;
#endif
}

#if HR_IOKIT
static int amdrm_call_scalar(uint32_t selector,
                             const uint64_t *scalarIn, uint32_t scalarInCount,
                             uint64_t *scalarOut, uint32_t *scalarOutCount)
{
    if (!g_amdrm.open || g_amdrm.connect == IO_OBJECT_NULL) return -1;
    kern_return_t kr = IOConnectCallScalarMethod(g_amdrm.connect,
                                                 selector,
                                                 scalarIn, scalarInCount,
                                                 scalarOut, scalarOutCount);
    return (kr == kIOReturnSuccess) ? 0 : (int)kr;
}
#endif

/* ======================================================================= */
/* connect / disconnect                                                     */
/* ======================================================================= */

int radv_macos_amdrm_connect(void)
{
#if HR_IOKIT
    if (g_amdrm.open) return 0;

    CFMutableDictionaryRef matching = IOServiceMatching("AMDRM");
    if (!matching) return -1;

    io_service_t svc = IOServiceGetMatchingService(kIOMasterPortDefault, matching);
    /* matching is consumed by IOServiceGetMatchingService; don't release. */
    if (svc == IO_OBJECT_NULL) {
        fprintf(stderr, "radv_macos: IOServiceMatching(\"AMDRM\") found no service\n");
        return -1;
    }

    io_connect_t connect = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &connect);
    if (kr != kIOReturnSuccess || connect == IO_OBJECT_NULL) {
        fprintf(stderr, "radv_macos: IOServiceOpen failed kr=0x%x\n", (unsigned)kr);
        IOObjectRelease(svc);
        return -1;
    }

    g_amdrm.service = svc;
    g_amdrm.connect = connect;
    g_amdrm.open = true;
    return 0;
#else
    return -1;
#endif
}

void radv_macos_amdrm_disconnect(void)
{
#if HR_IOKIT
    if (g_amdrm.open && g_amdrm.connect != IO_OBJECT_NULL) {
        IOServiceClose(g_amdrm.connect);
        g_amdrm.connect = IO_OBJECT_NULL;
    }
    if (g_amdrm.service != IO_OBJECT_NULL) {
        IOObjectRelease(g_amdrm.service);
        g_amdrm.service = IO_OBJECT_NULL;
    }
    g_amdrm.open = false;
#endif
}

/* ======================================================================= */
/* Public API: allocBO / freeBO / mapBO / submitIB / waitFence / getInfo    */
/* ======================================================================= */

int radv_macos_allocBO(uint64_t size, uint32_t flags, AMDRMBODesc *out)
{
    if (!out || size == 0) return -1;
    memset(out, 0, sizeof(*out));
#if HR_IOKIT
    if (!g_amdrm.open && radv_macos_amdrm_connect() != 0) return -1;

    /* Requirement path: IOConnectCallStructMethod. */
    AMDRMBOAllocIn in; memset(&in, 0, sizeof(in));
    in.size = size; in.flags = flags;
    AMDRMBODesc desc; memset(&desc, 0, sizeof(desc));
    int rc = amdrm_call_struct(kAMDRMSelectorAllocBO, &in, sizeof(in), &desc, sizeof(desc));
    if (rc == 0 && desc.handle != 0) { *out = desc; return 0; }

    /* Fallback for the kext's scalar-input ABI (still selector kAMDRMSelectorAllocBO). */
    uint64_t scalarIn[2] = { size, flags };
    uint64_t scalarOut[5]; memset(scalarOut, 0, sizeof(scalarOut));
    uint32_t scalarOutCount = 5;
    int sr = amdrm_call_scalar(kAMDRMSelectorAllocBO, scalarIn, 2, scalarOut, &scalarOutCount);
    if (sr == 0) {
        out->handle   = scalarOut[0];
        out->gpuAddr  = scalarOut[1];
        out->cpuAddr  = scalarOut[2];
        out->size     = scalarOut[3];
        out->physAddr = scalarOut[4];
        out->flags    = flags;
        return 0;
    }
    return rc != 0 ? rc : sr;
#else
    (void)size; (void)flags; return -1;
#endif
}

int radv_macos_freeBO(uint64_t handle)
{
#if HR_IOKIT
    if (!g_amdrm.open && radv_macos_amdrm_connect() != 0) return -1;

    /* Requirement path: IOConnectCallStructMethod. */
    uint64_t in = handle;
    int rc = amdrm_call_struct(kAMDRMSelectorFreeBO, &in, sizeof(in), NULL, 0);
    if (rc == 0) return 0;

    /* Fallback for scalar ABI. */
    uint64_t scalarIn[1] = { handle };
    int sr = amdrm_call_scalar(kAMDRMSelectorFreeBO, scalarIn, 1, NULL, NULL);
    return sr;
#else
    (void)handle; return -1;
#endif
}

/* mapBO: select kAMDRMSelectorMapBO then map kernel memory to user space. */
int radv_macos_mapBO(uint64_t handle, void **cpuAddr, uint64_t *size, void **mapOut)
{
#if HR_IOKIT
    if (!g_amdrm.open && radv_macos_amdrm_connect() != 0) return -1;
    if (cpuAddr) *cpuAddr = NULL;
    if (size) *size = 0;
    if (mapOut) *mapOut = NULL;

    /* call kAMDRMSelectorMapBO (struct + scalar attempts). */
    uint64_t in = handle;
    uint64_t mapScratch[3]; memset(mapScratch, 0, sizeof(mapScratch));
    int rc = amdrm_call_struct(kAMDRMSelectorMapBO, &in, sizeof(in), mapScratch, sizeof(mapScratch));
    if (rc != 0) {
        uint64_t scalarIn[1] = { handle };
        uint64_t scalarOut[3]; memset(scalarOut, 0, sizeof(scalarOut));
        uint32_t scalarOutCount = 3;
        rc = amdrm_call_scalar(kAMDRMSelectorMapBO, scalarIn, 1, scalarOut, &scalarOutCount);
        if (rc != 0) return rc;
        memcpy(mapScratch, scalarOut, sizeof(scalarOut));
    }

    /* map the BO memory object into our address space. */
    mach_vm_address_t addr = 0;
    mach_vm_size_t len = 0;
    kern_return_t kr = IOConnectMapMemory(g_amdrm.connect,
                                          kAMDRMMemoryTypeBO,
                                          mach_task_self(),
                                          &addr, &len, kIOMapAnywhere);
    if (kr != kIOReturnSuccess) {
        /* kext may require the handle as the memory type. */
        addr = 0; len = 0;
        kr = IOConnectMapMemory(g_amdrm.connect,
                                (uint32_t)handle,
                                mach_task_self(),
                                &addr, &len, kIOMapAnywhere);
    }
    if (kr != kIOReturnSuccess) {
        /* fall back to kernel-reported address. */
        if (cpuAddr) *cpuAddr = (void *)(uintptr_t)mapScratch[0];
        if (size) *size = mapScratch[1];
        return 0;
    }

    if (cpuAddr) *cpuAddr = (void *)(uintptr_t)addr;
    if (size) *size = (uint64_t)len;
    if (mapOut) *mapOut = (void *)(uintptr_t)addr;   /* for IOConnectUnmapMemory */
    return 0;
#else
    (void)handle; (void)cpuAddr; (void)size; (void)mapOut; return -1;
#endif
}

int radv_macos_unmapBO(void *mappedAddr, uint64_t size, uint32_t memType)
{
#if HR_IOKIT
    if (!g_amdrm.open || mappedAddr == NULL) return -1;
    kern_return_t kr = IOConnectUnmapMemory(g_amdrm.connect,
                                            memType ? memType : kAMDRMMemoryTypeBO,
                                            mach_task_self(),
                                            (mach_vm_address_t)(uintptr_t)mappedAddr);
    (void)size;
    return (kr == kIOReturnSuccess) ? 0 : (int)kr;
#else
    (void)mappedAddr; (void)size; (void)memType; return -1;
#endif
}

int radv_macos_submitIB(const AMDRMSubmitIB *submit)
{
    if (!submit) return -1;
#if HR_IOKIT
    if (!g_amdrm.open && radv_macos_amdrm_connect() != 0) return -1;
    /* kAMDRMSelectorSubmitIB uses structureInput AMDRMSubmitIB. */
    uint64_t scalarOut[1]; memset(scalarOut, 0, sizeof(scalarOut));
    int rc = amdrm_call_struct(kAMDRMSelectorSubmitIB, submit, sizeof(*submit), scalarOut, sizeof(scalarOut));
    return rc;
#else
    return -1;
#endif
}

int radv_macos_waitFence(AMDRMWaitFence *wf)
{
    if (!wf) return -1;
#if HR_IOKIT
    if (!g_amdrm.open && radv_macos_amdrm_connect() != 0) return -1;
    /* kAMDRMSelectorWaitFence uses structureInput + structureOutput AMDRMWaitFence. */
    AMDRMWaitFence in; memcpy(&in, wf, sizeof(in));
    AMDRMWaitFence out; memset(&out, 0, sizeof(out));
    int rc = amdrm_call_struct(kAMDRMSelectorWaitFence, &in, sizeof(in), &out, sizeof(out));
    memcpy(wf, &out, sizeof(*wf));
    return rc;
#else
    return -1;
#endif
}

int radv_macos_getInfo(AMDRMInfo *info)
{
    if (!info) return -1;
    memset(info, 0, sizeof(*info));
#if HR_IOKIT
    if (!g_amdrm.open && radv_macos_amdrm_connect() != 0) return -1;
    /* kAMDRMSelectorGetInfo uses structureOutput AMDRMInfo. */
    int rc = amdrm_call_struct(kAMDRMSelectorGetInfo, NULL, 0, info, sizeof(*info));
    return rc;
#else
    return -1;
#endif
}

/* ======================================================================= */
/* Requirement-named exports (C ABI). Same as radv_macos_* above.           */
/* ======================================================================= */

int allocBO(uint64_t size, uint32_t flags, AMDRMBODesc *out) { return radv_macos_allocBO(size, flags, out); }
int freeBO(uint64_t handle)                                   { return radv_macos_freeBO(handle); }
int mapBO(uint64_t handle, void **cpuAddr, uint64_t *size, void **mapOut) { return radv_macos_mapBO(handle, cpuAddr, size, mapOut); }
int submitIB(const AMDRMSubmitIB *submit)                     { return radv_macos_submitIB(submit); }
int waitFence(AMDRMWaitFence *wf)                             { return radv_macos_waitFence(wf); }
int getInfo(AMDRMInfo *info)                                  { return radv_macos_getInfo(info); }

/* ======================================================================= */
/* Existing radv_macos.* API (kept for compatibility; not removed).         */
/* ======================================================================= */

bool radv_macos_init(void) {
    int rc = radv_macos_amdrm_connect();
    if (rc != 0) {
        /* still report init; caller can run without kext. */
        fprintf(stderr, "radv_macos: init (AMDRM kext unavailable)\n");
    } else {
        fprintf(stderr, "radv_macos: init (AMDRM connected)\n");
    }
    return true;
}

void radv_macos_teardown(void) {
    radv_macos_amdrm_disconnect();
    fprintf(stderr, "radv_macos: teardown\n");
}

int radv_macos_open_device(uint32_t pci_dev, void **out_handle) {
    (void)pci_dev;
    if (radv_macos_amdrm_connect() != 0) {
        if (out_handle) *out_handle = NULL;
        return -1;
    }
#if HR_IOKIT
    /* return a stable handle = connection object pointer. */
    if (out_handle) *out_handle = (void *)(uintptr_t)(g_amdrm.connect ? g_amdrm.connect : 1);
#else
    if (out_handle) *out_handle = NULL;
#endif
    return 0;
}

void radv_macos_close_device(void *handle) {
    (void)handle;
    radv_macos_amdrm_disconnect();
}

int radv_macos_submit_command_buffer(void *handle, const void *cs, size_t size) {
    (void)handle;
    if (!cs || size == 0) return -1;
    /* Submit command stream as a PM4 indirect buffer. Caller supplies a GPU VA;
     * here we submit the CPU pointer-sized buffer length in dwords when a
     * connection exists, else report not implemented. */
#if HR_IOKIT
    AMDRMSubmitIB sub; memset(&sub, 0, sizeof(sub));
    sub.ibGPUAddr = (uint64_t)(uintptr_t)cs;   /* caller must provide GPU VA BO */
    sub.ibSizeDWORDs = (uint32_t)(size / 4u);
    sub.vmid = 0;
    sub.fenceAddr = 0;
    sub.fenceValue = 0;
    return radv_macos_submitIB(&sub);
#else
    (void)cs; (void)size; return -1;
#endif
}
