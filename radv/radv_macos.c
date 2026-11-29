/* radv_macos.c — macOS-specific RADV hooks backed by the AMDRM kext.
 *
 * Full real-C IOKit implementation talking to the HeavenlyRadeon "AMDRM"
 * kernel extension on AMD Radeon 610M (gfx1036, PCI 1002:1681).
 *
 *   IOServiceMatching("AMDRM")  -> find kernel service
 *   IOServiceOpen               -> open IOUserClient
 *   IOConnectCallScalarMethod   -> kAMDRMSelector* scalar ABI (kext-native)
 *   IOConnectCallStructMethod   -> kAMDRMSelector* struct ABI + fallback
 *   IOConnectMapMemory          -> map BO into user space
 *
 * Operations (kAMDRMSelector* matching kexts/AMDRM/AMDRM.h):
 *   kAMDRMSelectorAllocBO   (0)  allocBO   scalarIn{size,flags} -> scalarOut[5]
 *   kAMDRMSelectorFreeBO    (1)  freeBO    scalarIn{handle}
 *   kAMDRMSelectorMapBO     (2)  mapBO     scalarIn{handle} -> scalarOut{cpu,size,handle}
 *   kAMDRMSelectorSubmitIB  (3)  submitIB  structInput AMDRMSubmitIB
 *   kAMDRMSelectorWaitFence (4)  waitFence structIn+Out AMDRMWaitFence
 *   kAMDRMSelectorGetInfo   (5)  getInfo   structOutput AMDRMInfo
 *
 * Metal-on-RADV bridging: hr_metal_* helpers wrap buffer-object alloc/map +
 * PM4 command-buffer submission so a Metal plugin can back MTLBuffer /
 * MTLCommandBuffer with AMDRM + RADV without touching Metal types.
 *
 * Real C, buildable with clang + macOS SDK + IOKit.framework:
 *   clang -c radv_macos.c -o radv_macos.o \
 *     -isysroot "$(xcrun --sdk macosx --show-sdk-path)" -framework IOKit
 * On non-Apple platforms this file still compiles (calls return error).
 */

#include <stddef.h>
#include "radv_macos.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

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

#ifndef kIOMapAnywhere
#define kIOMapAnywhere 0x00000001u
#endif

/* kIOMasterPortDefault renamed kIOMainPortDefault on macOS 12+; keep both. */
#ifndef HR_IOMAIN_PORT
#if defined(kIOMainPortDefault)
#define HR_IOMAIN_PORT kIOMainPortDefault
#else
#define HR_IOMAIN_PORT kIOMasterPortDefault
#endif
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
/* IOConnectCallStructMethod wrapper + scalar (kext-native) wrapper         */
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
#else
static int amdrm_call_scalar(uint32_t selector,
                             const uint64_t *scalarIn, uint32_t scalarInCount,
                             uint64_t *scalarOut, uint32_t *scalarOutCount)
{
    (void)selector; (void)scalarIn; (void)scalarInCount; (void)scalarOut; (void)scalarOutCount;
    return -1;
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

    io_service_t svc = IOServiceGetMatchingService(HR_IOMAIN_PORT, matching);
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

bool radv_macos_amdrm_connected(void)
{
#if HR_IOKIT
    return g_amdrm.open && g_amdrm.connect != IO_OBJECT_NULL;
#else
    return false;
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

    /* Kext-native scalar ABI: scalarIn{size,flags}, scalarOut[5]. */
    uint64_t scalarIn[2] = { size, flags };
    uint64_t scalarOut[5]; memset(scalarOut, 0, sizeof(scalarOut));
    uint32_t scalarOutCount = 5;
    int sr = amdrm_call_scalar(kAMDRMSelectorAllocBO, scalarIn, 2, scalarOut, &scalarOutCount);
    if (sr == 0 && scalarOut[0] != 0) {
        out->handle   = scalarOut[0];
        out->gpuAddr  = scalarOut[1];
        out->cpuAddr  = scalarOut[2];
        out->size     = scalarOut[3];
        out->physAddr = scalarOut[4];
        out->flags    = flags;
        return 0;
    }

    /* Struct fallback (IOConnectCallStructMethod). */
    AMDRMBODesc desc; memset(&desc, 0, sizeof(desc));
    int rc = amdrm_call_struct(kAMDRMSelectorAllocBO, NULL, 0, &desc, sizeof(desc));
    if (rc == 0 && desc.handle != 0) { *out = desc; return 0; }
    return sr != 0 ? sr : rc;
#else
    (void)size; (void)flags; return -1;
#endif
}

int radv_macos_freeBO(uint64_t handle)
{
#if HR_IOKIT
    if (!g_amdrm.open && radv_macos_amdrm_connect() != 0) return -1;

    /* Kext-native scalar ABI: scalarIn{handle}. */
    uint64_t scalarIn[1] = { handle };
    int sr = amdrm_call_scalar(kAMDRMSelectorFreeBO, scalarIn, 1, NULL, NULL);
    if (sr == 0) return 0;

    /* Struct fallback. */
    uint64_t in = handle;
    return amdrm_call_struct(kAMDRMSelectorFreeBO, &in, sizeof(in), NULL, 0);
#else
    (void)handle; return -1;
#endif
}

/* mapBO: kAMDRMSelectorMapBO (scalar/struct) then IOConnectMapMemory. */
int radv_macos_mapBO(uint64_t handle, void **cpuAddr, uint64_t *size, void **mapOut)
{
#if HR_IOKIT
    if (!g_amdrm.open && radv_macos_amdrm_connect() != 0) return -1;
    if (cpuAddr) *cpuAddr = NULL;
    if (size) *size = 0;
    if (mapOut) *mapOut = NULL;

    /* call kAMDRMSelectorMapBO (kext-native scalar first, struct fallback). */
    uint64_t mapScratch[3]; memset(mapScratch, 0, sizeof(mapScratch));
    uint64_t scalarIn[1] = { handle };
    uint64_t scalarOut[3]; memset(scalarOut, 0, sizeof(scalarOut));
    uint32_t scalarOutCount = 3;
    int rc = amdrm_call_scalar(kAMDRMSelectorMapBO, scalarIn, 1, scalarOut, &scalarOutCount);
    if (rc == 0) {
        memcpy(mapScratch, scalarOut, sizeof(scalarOut));
    } else {
        uint64_t in = handle;
        rc = amdrm_call_struct(kAMDRMSelectorMapBO, &in, sizeof(in), mapScratch, sizeof(mapScratch));
        if (rc != 0) return rc;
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
    /* kAMDRMSelectorSubmitIB uses structureInput AMDRMSubmitIB (IOConnectCallStructMethod). */
    int rc = amdrm_call_struct(kAMDRMSelectorSubmitIB, submit, sizeof(*submit), NULL, 0);
    if (rc == 0) return 0;

    /* scalar fallback (kext also accepts scalarIn[0..4]). */
    uint64_t scalarIn[5];
    scalarIn[0] = submit->ibGPUAddr;
    scalarIn[1] = submit->ibSizeDWORDs;
    scalarIn[2] = submit->vmid;
    scalarIn[3] = submit->fenceAddr;
    scalarIn[4] = submit->fenceValue;
    return amdrm_call_scalar(kAMDRMSelectorSubmitIB, scalarIn, 5, NULL, NULL);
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
    return amdrm_call_struct(kAMDRMSelectorGetInfo, NULL, 0, info, sizeof(*info));
#else
    return -1;
#endif
}

/* ======================================================================= */
/* Requirement-named exports (C ABI). Same as radv_macos_* above.           */
/* ======================================================================= */

int allocBO(uint64_t size, uint32_t flags, AMDRMBODesc *out) { return radv_macos_allocBO(size, flags, out); }
int freeBO(uint64_t handle)                                  { return radv_macos_freeBO(handle); }
int mapBO(uint64_t handle, void **cpuAddr, uint64_t *size, void **mapOut) { return radv_macos_mapBO(handle, cpuAddr, size, mapOut); }
int submitIB(const AMDRMSubmitIB *submit)                    { return radv_macos_submitIB(submit); }
int waitFence(AMDRMWaitFence *wf)                            { return radv_macos_waitFence(wf); }
int getInfo(AMDRMInfo *info)                                 { return radv_macos_getInfo(info); }

/* ======================================================================= */
/* Metal-on-RADV bridging                                                   */
/* ======================================================================= */

int hr_metal_buffer_create(uint64_t size, uint32_t flags, HRMetalBuffer *out)
{
    if (!out || size == 0) return -1;
    memset(out, 0, sizeof(*out));

    AMDRMBODesc desc; memset(&desc, 0, sizeof(desc));
    uint32_t useFlags = flags ? flags
        : (kAMDRMBOCpuVisible | kAMDRMBOGpuVisible | kAMDRMBOWriteable |
           kAMDRMBOPinned | kAMDRMBOContiguous);
    if (radv_macos_allocBO(size, useFlags, &desc) != 0) return -1;

    out->handle  = desc.handle;
    out->size    = desc.size ? desc.size : size;
    out->gpuAddr = desc.gpuAddr;
    out->flags   = useFlags;

    /* map for CPU access (Metal shared-storage on iGPU). */
    void *cpu = NULL; uint64_t mapSize = 0; void *mapOut = NULL;
    if (radv_macos_mapBO(desc.handle, &cpu, &mapSize, &mapOut) == 0) {
        out->cpuAddr = cpu;
        if (mapSize) out->size = mapSize;
    } else {
        out->cpuAddr = (void *)(uintptr_t)desc.cpuAddr;   /* kernel-reported */
    }
    return 0;
}

int hr_metal_buffer_destroy(HRMetalBuffer *buf)
{
    if (!buf) return -1;
    if (buf->cpuAddr) {
        radv_macos_unmapBO(buf->cpuAddr, buf->size, kAMDRMMemoryTypeBO);
    }
    int rc = radv_macos_freeBO(buf->handle);
    memset(buf, 0, sizeof(*buf));
    return rc;
}

int hr_metal_submit_command_buffer(HRMetalBuffer *buf, uint32_t ibSizeDWORDs,
                                   uint64_t fenceAddr, uint32_t fenceValue)
{
    if (!buf || buf->gpuAddr == 0) return -1;
    AMDRMSubmitIB sub; memset(&sub, 0, sizeof(sub));
    sub.ibGPUAddr   = buf->gpuAddr;     /* PM4 indirect buffer in a BO */
    sub.ibSizeDWORDs = ibSizeDWORDs;
    sub.vmid        = 0;
    sub.fenceAddr   = fenceAddr;
    sub.fenceValue  = fenceValue;
    return radv_macos_submitIB(&sub);
}

int hr_metal_wait_fence(uint64_t fenceAddr, uint64_t value, uint32_t timeoutMs,
                        uint64_t *completed, uint32_t *signaled)
{
    AMDRMWaitFence wf; memset(&wf, 0, sizeof(wf));
    wf.fenceAddr = fenceAddr;
    wf.value     = value;
    wf.timeoutMs = timeoutMs;
    int rc = radv_macos_waitFence(&wf);
    if (completed) *completed = wf.completed;
    if (signaled)  *signaled  = wf.signaled;
    return rc;
}

/* ======================================================================= */
/* Existing radv_macos.* API (kept for compatibility; not removed).         */
/* ======================================================================= */

bool radv_macos_init(void) {
    int rc = radv_macos_amdrm_connect();
    if (rc != 0) {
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
    if (out_handle) *out_handle = (void *)(uintptr_t)(g_amdrm.connect ? g_amdrm.connect : (io_connect_t)1);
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
    /* Submit command stream as a PM4 indirect buffer. `cs` must reference a
     * GPU-VA BO on the AMDRM GFX ring; size is bytes -> dwords. */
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
