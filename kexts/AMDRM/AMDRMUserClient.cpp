/*
 * AMDRMUserClient.cpp - IOUserClient for RADV ioctl communication
 * Provides the userspace interface for Mesa RADV to talk to AMDRM kext.
 */

#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <mach/mach_types.h>
#include <sys/errno.h>

#include "AMDRM.h"
#include "AMDRMUserClient.h"

/* ------------------------------------------------------------------ */
/* Method dispatch table (RADV ioctls)                                 */
/* ------------------------------------------------------------------ */

enum {
    kAMDRMUserClientOpen = 0,
    kAMDRMUserClientClose,
    kAMDRMUserClientGetInfo,
    kAMDRMUserClientAllocBO,
    kAMDRMUserClientFreeBO,
    kAMDRMUserClientMapBO,
    kAMDRMUserClientSubmitIB,
    kAMDRMUserClientWaitFence,
    kAMDRMUserClientGemOp,
    kAMDRMUserClientNumMethods
};

/* ------------------------------------------------------------------ */
/* AMDRMUserClient implementation                                      */
/* ------------------------------------------------------------------ */

OSDefineMetaClassAndStructors(AMDRMUserClient, IOUserClient)

AMDRMUserClient *AMDRMUserClient::withTask(task_t owningTask, AMDRM *provider)
{
    AMDRMUserClient *client = new AMDRMUserClient;
    if (!client)
        return NULL;
    if (!client->init()) {
        client->release();
        return NULL;
    }
    client->fTask = owningTask;
    client->fProvider = provider;
    if (provider)
        provider->retain();
    return client;
}

bool AMDRMUserClient::init()
{
    if (!IOUserClient::init())
        return false;
    fTask = NULL;
    fProvider = NULL;
    fConnected = false;
    memset(&fState, 0, sizeof(fState));
    return true;
}

void AMDRMUserClient::free()
{
    if (fProvider) {
        fProvider->release();
        fProvider = NULL;
    }
    IOUserClient::free();
}

bool AMDRMUserClient::start(IOService *provider)
{
    if (!IOUserClient::start(provider))
        return false;
    return true;
}

/* ------------------------------------------------------------------ */
/* Client lifecycle                                                   */
/* ------------------------------------------------------------------ */

IOReturn AMDRMUserClient::clientClose()
{
    IOLog("AMDRMUserClient: clientClose\n");
    fConnected = false;
    return kIOReturnSuccess;
}

IOReturn AMDRMUserClient::clientDied()
{
    IOLog("AMDRMUserClient: clientDied\n");
    fConnected = false;
    return kIOReturnSuccess;
}

/* ------------------------------------------------------------------ */
/* External method dispatch                                           */
/* ------------------------------------------------------------------ */

IOReturn AMDRMUserClient::externalMethod(uint32_t selector,
                                         IOExternalMethodArguments *args,
                                         IOExternalMethodDispatch *dispatch,
                                         OSObject *target,
                                         void *reference)
{
    (void)dispatch; (void)target; (void)reference;

    switch (selector) {
        case kAMDRMUserClientOpen:
            return methodOpen(args);
        case kAMDRMUserClientClose:
            return methodClose(args);
        case kAMDRMUserClientGetInfo:
            return methodGetInfo(args);
        case kAMDRMUserClientAllocBO:
            return methodAllocBO(args);
        case kAMDRMUserClientFreeBO:
            return methodFreeBO(args);
        case kAMDRMUserClientMapBO:
            return methodMapBO(args);
        case kAMDRMUserClientSubmitIB:
            return methodSubmitIB(args);
        case kAMDRMUserClientWaitFence:
            return methodWaitFence(args);
        case kAMDRMUserClientGemOp:
            return methodGemOp(args);
        default:
            return kIOReturnBadArgument;
    }
}

/* ------------------------------------------------------------------ */
/* Method implementations (stubs)                                    */
/* ------------------------------------------------------------------ */

IOReturn AMDRMUserClient::methodOpen(IOExternalMethodArguments *args)
{
    (void)args;
    fConnected = true;
    IOLog("AMDRMUserClient: open\n");
    return kIOReturnSuccess;
}

IOReturn AMDRMUserClient::methodClose(IOExternalMethodArguments *args)
{
    (void)args;
    fConnected = false;
    IOLog("AMDRMUserClient: close\n");
    return kIOReturnSuccess;
}

IOReturn AMDRMUserClient::methodGetInfo(IOExternalMethodArguments *args)
{
    /* Return GPU info to userspace */
    if (!args || !args->scalarOutput || args->scalarOutputCount < 4)
        return kIOReturnBadArgument;

    if (fProvider) {
        args->scalarOutput[0] = fProvider->readVID();
        args->scalarOutput[1] = fProvider->readDID();
        args->scalarOutput[2] = (uint64_t)fProvider->vramSize();
        args->scalarOutput[3] = (uint64_t)fProvider->gttSize();
    } else {
        args->scalarOutput[0] = AMD_VENDOR_ID;
        args->scalarOutput[1] = AMD_DEVICE_ID_610M;
        args->scalarOutput[2] = AMDRM_VRAM_SIZE_DEFAULT;
        args->scalarOutput[3] = AMDRM_GTT_SIZE_DEFAULT;
    }
    args->scalarOutputCount = 4;
    return kIOReturnSuccess;
}

IOReturn AMDRMUserClient::methodAllocBO(IOExternalMethodArguments *args)
{
    /* Allocate a buffer object in GTT/VRAM */
    if (!args || args->scalarInputCount < 2)
        return kIOReturnBadArgument;

    uint64_t size = args->scalarInput[0];
    uint32_t domain = (uint32_t)args->scalarInput[1]; /* 0=VRAM 1=GTT */

    uint64_t handle = 0;
    uint64_t gpuAddr = 0;

    /* Stub: assign a fake handle */
    static uint64_t nextHandle = 1;
    handle = nextHandle++;
    gpuAddr = (domain == 0) ? 0x10000000ULL : 0x20000000ULL;
    gpuAddr += handle * 0x1000;

    if (args->scalarOutputCount >= 2) {
        args->scalarOutput[0] = handle;
        args->scalarOutput[1] = gpuAddr;
        args->scalarOutputCount = 2;
    }
    (void)size;
    IOLog("AMDRMUserClient: allocBO size=%llu domain=%u -> handle=%llu\n",
          (unsigned long long)size, domain, (unsigned long long)handle);
    return kIOReturnSuccess;
}

IOReturn AMDRMUserClient::methodFreeBO(IOExternalMethodArguments *args)
{
    if (!args || args->scalarInputCount < 1)
        return kIOReturnBadArgument;
    uint64_t handle = args->scalarInput[0];
    IOLog("AMDRMUserClient: freeBO handle=%llu\n", (unsigned long long)handle);
    return kIOReturnSuccess;
}

IOReturn AMDRMUserClient::methodMapBO(IOExternalMethodArguments *args)
{
    if (!args || args->scalarInputCount < 1)
        return kIOReturnBadArgument;
    uint64_t handle = args->scalarInput[0];

    /* Return a mmap token (stub) */
    if (args->scalarOutputCount >= 1) {
        args->scalarOutput[0] = handle; /* mmap offset token */
        args->scalarOutputCount = 1;
    }
    IOLog("AMDRMUserClient: mapBO handle=%llu\n", (unsigned long long)handle);
    return kIOReturnSuccess;
}

IOReturn AMDRMUserClient::methodSubmitIB(IOExternalMethodArguments *args)
{
    if (!args || args->scalarInputCount < 3)
        return kIOReturnBadArgument;
    uint32_t ringId = (uint32_t)args->scalarInput[0];
    uint64_t ibAddr = args->scalarInput[1];
    uint32_t ibSize = (uint32_t)args->scalarInput[2];

    if (fProvider) {
        return fProvider->submitIB(ringId, ibAddr, ibSize);
    }
    return kIOReturnNotReady;
}

IOReturn AMDRMUserClient::methodWaitFence(IOExternalMethodArguments *args)
{
    if (!args || args->scalarInputCount < 2)
        return kIOReturnBadArgument;
    uint64_t fence = args->scalarInput[0];
    uint64_t timeoutNs = args->scalarInput[1];
    IOLog("AMDRMUserClient: waitFence fence=%llu timeout=%llu\n",
          (unsigned long long)fence, (unsigned long long)timeoutNs);
    /* Stub: always success */
    return kIOReturnSuccess;
}

IOReturn AMDRMUserClient::methodGemOp(IOExternalMethodArguments *args)
{
    /* Generic GEM ioctl passthrough (stub) */
    if (!args)
        return kIOReturnBadArgument;
    IOLog("AMDRMUserClient: gemOp\n");
    return kIOReturnSuccess;
}

/* ------------------------------------------------------------------ */
/* Memory mapping for userspace                                       */
/* ------------------------------------------------------------------ */

IOReturn AMDRMUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
                                             IOMemoryDescriptor **memory)
{
    (void)type; (void)options;
    if (memory)
        *memory = NULL;
    return kIOReturnUnsupported;
}

/* ------------------------------------------------------------------ */
/* Static external method table (for IOUserClient compatibility)       */
/* ------------------------------------------------------------------ */

IOExternalMethodDispatch AMDRMUserClient::sMethods[kAMDRMUserClientNumMethods] = {
    /* placeholder entries; real impl uses externalMethod override */
};

IOReturn AMDRMUserClient::getTargetAndMethodForIndex(IOService **targetP,
                                                    UInt64 *refCon,
                                                    UInt32 index)
{
    if (index >= kAMDRMUserClientNumMethods)
        return kIOReturnBadArgument;
    *targetP = this;
    *refCon = index;
    return kIOReturnSuccess;
}
