/*
 * AMDRM.cpp - IOKit kernel extension for AMD Radeon 610M (gfx1036)
 * PCI ID: 1002:1681
 *
 * Ports a subset of the Linux amdgpu driver to macOS/Darwin via IOKit.
 * Targets the Radeon 610M integrated GPU (Rembrandt/Raphael family, RDNA2).
 *
 * Copyright (c) 2026 HeavenlyRadeon Project
 */

#include <IOKit/IOService.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSObject.h>
#include <mach/mach_types.h>
#include <sys/systm.h>
#include <kern/clock.h>

#include "AMDRM.h"
#include "AMDRMUserClient.h"
#include "AMDRMRegisters.h"

/* ------------------------------------------------------------------ */
/* Module-level constants                                             */
/* ------------------------------------------------------------------ */

#define AMDRM_DRIVER_NAME       "AMDRM"
#define AMDRM_CLASS_NAME        "AMDRM"
#define AMD_VENDOR_ID           0x1002
#define AMD_DEVICE_ID_610M      0x1681
#define AMDRM_BAR0_INDEX        0
#define AMDRM_MMIO_SIZE         (256 * 1024)   /* 256 KiB register window */
#define AMDRM_PAGE_SIZE         4096

/* Register offsets (gfx10 / RDNA2) */
#define REG_MM_INDEX            0x0000
#define REG_MM_DATA             0x0004
#define REG_PCIE_INDEX          0x0038
#define REG_PCIE_DATA           0x003C

#define RREG32_NO_KIQ           0
#define WREG32_NO_KIQ           0

/* GFX ring constants */
#define AMDRM_GFX_RING_SIZE     (1 * 1024 * 1024)
#define AMDRM_MAX_RINGS         8

/* Memory controller */
#define AMDRM_VRAM_SIZE_DEFAULT (512ULL * 1024 * 1024)   /* 512 MiB carveout */
#define AMDRM_GTT_SIZE_DEFAULT  (2ULL * 1024 * 1024 * 1024) /* 2 GiB GTT */

/* Firmware blob identifiers */
#define FW_PSP_SOS              "psp_sos.bin"
#define FW_PSP_TOC              "psp_toc.bin"
#define FW_GFX_ME               "gfx_me.bin"
#define FW_GFX_PFP              "gfx_pfp.bin"
#define FW_GFX_CE               "gfx_ce.bin"
#define FW_SDMA0                "sdma0.bin"
#define FW_VCN                  "vcn.bin"
#define FW_DMCUB                "dmcub.bin"

/* ------------------------------------------------------------------ */
/* AMDRM class definition                                             */
/* ------------------------------------------------------------------ */

class AMDRM : public IOService
{
    OSDeclareDefaultStructors(AMDRM)

public:
    /* IOService overrides */
    virtual bool init(OSDictionary *dictionary = 0) override;
    virtual void free() override;
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual IOReturn terminate(IOOptionBits options = 0) override;

    /* PCI */
    virtual bool pciInit(IOPCIDevice *dev);
    virtual void pciTeardown();

    /* GPU identification */
    virtual bool identifyGPU();
    virtual uint32_t readDID();
    virtual uint32_t readVID();
    virtual uint32_t readRevision();
    virtual const char *gpuFamilyName();

    /* Register access */
    virtual uint32_t amdgpu_rreg(uint32_t reg);
    virtual void     amdgpu_wreg(uint32_t reg, uint32_t val);
    virtual uint32_t amdgpu_rreg_mmio(uint32_t reg);
    virtual void     amdgpu_wreg_mmio(uint32_t reg, uint32_t val);
    virtual uint64_t amdgpu_rreg64(uint32_t reg);
    virtual void     amdgpu_wreg64(uint32_t reg, uint64_t val);

    /* Memory controller */
    virtual bool mcInit();
    virtual bool gttInit();
    virtual bool vramInit();
    virtual void mcTeardown();
    virtual uint64_t vramSize() { return fVramSize; }
    virtual uint64_t gttSize()  { return fGttSize; }

    /* Power management (SMU) */
    virtual bool smuInit();
    virtual void smuTeardown();
    virtual IOReturn smuSendMessage(uint32_t msg, uint32_t param, uint32_t *resp);
    virtual bool smuLoadFirmware();

    /* Display controller (DCN) */
    virtual bool dcInit();
    virtual void dcTeardown();
    virtual bool dcDetectConnectors();

    /* Firmware (PSP) */
    virtual bool pspInit();
    virtual void pspTeardown();
    virtual bool pspLoadFirmware(const char *name);
    virtual bool pspExecute();

    /* GFX rings */
    virtual bool gfxInit();
    virtual void gfxTeardown();
    virtual bool ringInit(int ringId);
    virtual IOReturn submitIB(int ringId, uint64_t ibAddr, uint32_t ibSize);

    /* Interrupts */
    virtual bool interruptInit();
    virtual void interruptTeardown();
    virtual void interruptHandler(void *refCon, IOService *nub, int source);

    /* User client factory */
    virtual IOReturn newUserClient(task_t owningTask, void *securityID,
                                  UInt32 type, IOUserClient **handler);

    /* Work loop / command gate */
    virtual IOWorkLoop   *getWorkLoop() { return fWorkLoop; }
    virtual IOCommandGate *getCommandGate() { return fCommandGate; }

    /* State */
    virtual bool isInitialized() { return fInitialized; }

private:
    /* PCI */
    IOPCIDevice          *fPciDevice;
    IOMemoryMap          *fBar0Map;
    volatile uint8_t     *fMmioBase;
    IOPhysicalAddress    fBar0Phys;
    IOByteCount          fBar0Size;

    /* GPU identity */
    uint32_t             fVendorId;
    uint32_t             fDeviceId;
    uint32_t             fRevision;
    uint32_t             fFamily;
    char                 fChipName[64];

    /* Memory */
    IOBufferMemoryDescriptor *fVramBuffer;
    IOBufferMemoryDescriptor *fGttBuffer;
    uint64_t             fVramSize;
    uint64_t             fGttSize;
    uint64_t             fVramPhysBase;
    uint64_t             fGttPhysBase;

    /* Rings */
    struct AmdRing {
        int      id;
        bool     initialized;
        uint64_t gpuAddr;
        uint32_t *cpuPtr;
        uint32_t size;
        uint32_t wptr;
        uint32_t rptr;
    };
    AmdRing              fRings[AMDRM_MAX_RINGS];
    int                  fNumRings;

    /* Firmware state */
    bool                 fPspLoaded;
    bool                 fSmuLoaded;
    bool                 fDcLoaded;

    /* Work loop */
    IOWorkLoop           *fWorkLoop;
    IOCommandGate        *fCommandGate;
    IOInterruptEventSource *fInterruptSource;

    /* Flags */
    bool                 fInitialized;
    bool                 fPciInitialized;
    bool                 fMcInitialized;
    bool                 fGfxInitialized;
};

/* ------------------------------------------------------------------ */
/* OSObject boilerplate                                               */
/* ------------------------------------------------------------------ */

OSDefineMetaClassAndStructors(AMDRM, IOService)

/* ------------------------------------------------------------------ */
/* init / free                                                       */
/* ------------------------------------------------------------------ */

bool AMDRM::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary))
        return false;

    fPciDevice      = NULL;
    fBar0Map        = NULL;
    fMmioBase       = NULL;
    fBar0Phys       = 0;
    fBar0Size       = 0;

    fVendorId       = 0;
    fDeviceId       = 0;
    fRevision       = 0;
    fFamily         = 0;
    memset(fChipName, 0, sizeof(fChipName));

    fVramBuffer     = NULL;
    fGttBuffer      = NULL;
    fVramSize       = AMDRM_VRAM_SIZE_DEFAULT;
    fGttSize        = AMDRM_GTT_SIZE_DEFAULT;
    fVramPhysBase   = 0;
    fGttPhysBase    = 0;

    fNumRings       = 0;
    for (int i = 0; i < AMDRM_MAX_RINGS; i++) {
        fRings[i].id          = i;
        fRings[i].initialized = false;
        fRings[i].gpuAddr     = 0;
        fRings[i].cpuPtr      = NULL;
        fRings[i].size        = 0;
        fRings[i].wptr        = 0;
        fRings[i].rptr        = 0;
    }

    fPspLoaded      = false;
    fSmuLoaded      = false;
    fDcLoaded       = false;

    fWorkLoop       = NULL;
    fCommandGate    = NULL;
    fInterruptSource= NULL;

    fInitialized    = false;
    fPciInitialized = false;
    fMcInitialized  = false;
    fGfxInitialized = false;

    IOLog("%s: init complete\n", AMDRM_DRIVER_NAME);
    return true;
}

void AMDRM::free()
{
    IOLog("%s: free\n", AMDRM_DRIVER_NAME);

    if (fInterruptSource) { fInterruptSource->release(); fInterruptSource = NULL; }
    if (fCommandGate)     { fCommandGate->release();     fCommandGate     = NULL; }
    if (fWorkLoop)        { fWorkLoop->release();        fWorkLoop        = NULL; }

    mcTeardown();

    if (fBar0Map) { fBar0Map->release(); fBar0Map = NULL; fMmioBase = NULL; }

    IOService::free();
}

/* ------------------------------------------------------------------ */
/* start / stop / terminate                                          */
/* ------------------------------------------------------------------ */

bool AMDRM::start(IOService *provider)
{
    IOLog("%s: start\n", AMDRM_DRIVER_NAME);

    if (!IOService::start(provider))
        return false;

    /* Work loop + command gate */
    fWorkLoop = IOWorkLoop::workLoop();
    if (!fWorkLoop) {
        IOLog("%s: failed to create work loop\n", AMDRM_DRIVER_NAME);
        return false;
    }
    fCommandGate = IOCommandGate::commandGate(this);
    if (!fCommandGate || fWorkLoop->addEventSource(fCommandGate) != kIOReturnSuccess) {
        IOLog("%s: failed to create command gate\n", AMDRM_DRIVER_NAME);
        return false;
    }

    /* PCI init */
    if (!pciInit((IOPCIDevice *)provider)) {
        IOLog("%s: PCI init failed\n", AMDRM_DRIVER_NAME);
        return false;
    }
    fPciInitialized = true;

    /* GPU identification */
    if (!identifyGPU()) {
        IOLog("%s: GPU identification failed\n", AMDRM_DRIVER_NAME);
        stop(provider);
        return false;
    }
    IOLog("%s: identified %s (VID=0x%04x DID=0x%04x rev=0x%02x)\n",
          AMDRM_DRIVER_NAME, fChipName, fVendorId, fDeviceId, fRevision);

    /* Interrupts */
    if (!interruptInit()) {
        IOLog("%s: interrupt init failed (non-fatal)\n", AMDRM_DRIVER_NAME);
    }

    /* Memory controller */
    if (!mcInit()) {
        IOLog("%s: memory controller init failed\n", AMDRM_DRIVER_NAME);
        stop(provider);
        return false;
    }
    fMcInitialized = true;

    /* Firmware: PSP */
    if (!pspInit()) {
        IOLog("%s: PSP init failed (non-fatal)\n", AMDRM_DRIVER_NAME);
    }

    /* SMU */
    if (!smuInit()) {
        IOLog("%s: SMU init failed (non-fatal)\n", AMDRM_DRIVER_NAME);
    }

    /* GFX */
    if (!gfxInit()) {
        IOLog("%s: GFX init failed (non-fatal)\n", AMDRM_DRIVER_NAME);
    } else {
        fGfxInitialized = true;
    }

    /* Display */
    if (!dcInit()) {
        IOLog("%s: DC init failed (non-fatal)\n", AMDRM_DRIVER_NAME);
    }

    fInitialized = true;
    registerService();
    IOLog("%s: start complete\n", AMDRM_DRIVER_NAME);
    return true;
}

void AMDRM::stop(IOService *provider)
{
    IOLog("%s: stop\n", AMDRM_DRIVER_NAME);

    fInitialized = false;

    dcTeardown();
    gfxTeardown();
    smuTeardown();
    pspTeardown();
    interruptTeardown();

    if (fMcInitialized) {
        mcTeardown();
        fMcInitialized = false;
    }

    if (fPciInitialized) {
        pciTeardown();
        fPciInitialized = false;
    }

    IOService::stop(provider);
}

IOReturn AMDRM::terminate(IOOptionBits options)
{
    IOLog("%s: terminate\n", AMDRM_DRIVER_NAME);
    stop(getProvider());
    return IOService::terminate(options);
}

/* ------------------------------------------------------------------ */
/* PCI init / teardown                                               */
/* ------------------------------------------------------------------ */

bool AMDRM::pciInit(IOPCIDevice *dev)
{
    if (!dev)
        return false;

    fPciDevice = dev;
    fPciDevice->retain();

    /* Enable I/O + memory + bus master */
    fPciDevice->setMemoryEnable(true);
    fPciDevice->setBusMasterEnable(true);

    /* Read BAR0 */
    fBar0Phys = fPciDevice->getDeviceMemoryWithIndex(AMDRM_BAR0_INDEX) ?
                fPciDevice->getDeviceMemoryWithIndex(AMDRM_BAR0_INDEX)->getPhysicalAddress() : 0;

    IOMemoryDescriptor *bar0Desc = fPciDevice->getDeviceMemoryWithIndex(AMDRM_BAR0_INDEX);
    if (!bar0Desc) {
        IOLog("%s: BAR0 memory descriptor not found\n", AMDRM_DRIVER_NAME);
        return false;
    }

    fBar0Size = bar0Desc->getLength();
    if (fBar0Size == 0 || fBar0Size > (64ULL * 1024 * 1024)) {
        fBar0Size = AMDRM_MMIO_SIZE;
    }

    fBar0Map = bar0Desc->createMappingInTask(kernel_task, 0,
                                            kIOMapAnywhere | kIOMapInhibitCache);
    if (!fBar0Map) {
        IOLog("%s: failed to map BAR0\n", AMDRM_DRIVER_NAME);
        return false;
    }

    fMmioBase = (volatile uint8_t *)fBar0Map->getVirtualAddress();
    if (!fMmioBase) {
        IOLog("%s: BAR0 virtual address is null\n", AMDRM_DRIVER_NAME);
        fBar0Map->release();
        fBar0Map = NULL;
        return false;
    }

    IOLog("%s: BAR0 phys=0x%llx size=0x%llx vaddr=%p\n",
          AMDRM_DRIVER_NAME, (unsigned long long)fBar0Phys,
          (unsigned long long)fBar0Size, (void *)fMmioBase);

    /* Enable MSI if available */
    if (fPciDevice->hasPCIPowerManagement()) {
        /* best-effort */
    }

    return true;
}

void AMDRM::pciTeardown()
{
    if (fBar0Map) {
        fBar0Map->release();
        fBar0Map = NULL;
        fMmioBase = NULL;
    }
    if (fPciDevice) {
        fPciDevice->setBusMasterEnable(false);
        fPciDevice->setMemoryEnable(false);
        fPciDevice->release();
        fPciDevice = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* GPU identification                                                */
/* ------------------------------------------------------------------ */

uint32_t AMDRM::readDID()
{
    /* PCI config space device ID */
    if (fPciDevice)
        return fPciDevice->configRead16(kIOPCIConfigDeviceID);
    return 0;
}

uint32_t AMDRM::readVID()
{
    if (fPciDevice)
        return fPciDevice->configRead16(kIOPCIConfigVendorID);
    return 0;
}

uint32_t AMDRM::readRevision()
{
    if (fPciDevice)
        return fPciDevice->configRead8(kIOPCIConfigRevisionID);
    return 0;
}

const char *AMDRM::gpuFamilyName()
{
    switch (fDeviceId) {
        case 0x1681: return "Radeon 610M (gfx1036/RDNA2)";
        case 0x164E: return "Radeon 680M (gfx1035)";
        case 0x1680: return "Radeon 660M (gfx1034)";
        default:     return "Unknown AMD GPU";
    }
}

bool AMDRM::identifyGPU()
{
    fVendorId = readVID();
    fDeviceId = readDID();
    fRevision = readRevision();

    if (fVendorId != AMD_VENDOR_ID) {
        IOLog("%s: unexpected vendor 0x%04x\n", AMDRM_DRIVER_NAME, fVendorId);
        return false;
    }
    if (fDeviceId != AMD_DEVICE_ID_610M) {
        IOLog("%s: device 0x%04x is not 610M, continuing anyway\n",
              AMDRM_DRIVER_NAME, fDeviceId);
    }

    snprintf(fChipName, sizeof(fChipName), "%s", gpuFamilyName());
    fFamily = 0x0A36; /* gfx1036 */

    /* Read a known register to sanity-check MMIO */
    uint32_t scratch = amdgpu_rreg(0x0000);
    IOLog("%s: MMIO sanity read 0x%08x\n", AMDRM_DRIVER_NAME, scratch);

    return true;
}

/* ------------------------------------------------------------------ */
/* Register access helpers                                            */
/* ------------------------------------------------------------------ */

uint32_t AMDRM::amdgpu_rreg_mmio(uint32_t reg)
{
    if (!fMmioBase)
        return 0xFFFFFFFF;
    if (reg + 4 > fBar0Size)
        return 0xFFFFFFFF;
    return *(volatile uint32_t *)(fMmioBase + reg);
}

void AMDRM::amdgpu_wreg_mmio(uint32_t reg, uint32_t val)
{
    if (!fMmioBase)
        return;
    if (reg + 4 > fBar0Size)
        return;
    *(volatile uint32_t *)(fMmioBase + reg) = val;
    (void) *(volatile uint32_t *)(fMmioBase + reg); /* post-write flush */
}

uint32_t AMDRM::amdgpu_rreg(uint32_t reg)
{
    /* Indirect access via MM_INDEX/DATA for high register space */
    if (reg < 0x10000) {
        return amdgpu_rreg_mmio(reg);
    }
    amdgpu_wreg_mmio(REG_MM_INDEX, reg);
    (void)amdgpu_rreg_mmio(REG_MM_INDEX);
    return amdgpu_rreg_mmio(REG_MM_DATA);
}

void AMDRM::amdgpu_wreg(uint32_t reg, uint32_t val)
{
    if (reg < 0x10000) {
        amdgpu_wreg_mmio(reg, val);
        return;
    }
    amdgpu_wreg_mmio(REG_MM_INDEX, reg);
    amdgpu_wreg_mmio(REG_MM_DATA, val);
}

uint64_t AMDRM::amdgpu_rreg64(uint32_t reg)
{
    uint32_t lo = amdgpu_rreg(reg);
    uint32_t hi = amdgpu_rreg(reg + 4);
    return ((uint64_t)hi << 32) | lo;
}

void AMDRM::amdgpu_wreg64(uint32_t reg, uint64_t val)
{
    amdgpu_wreg(reg,     (uint32_t)(val & 0xFFFFFFFF));
    amdgpu_wreg(reg + 4, (uint32_t)(val >> 32));
}

/* ------------------------------------------------------------------ */
/* Memory controller (GTT/VRAM) for iGPU shared memory               */
/* ------------------------------------------------------------------ */

bool AMDRM::mcInit()
{
    IOLog("%s: mcInit (vram=%llu gtt=%llu)\n", AMDRM_DRIVER_NAME,
          (unsigned long long)fVramSize, (unsigned long long)fGttSize);

    /* Allocate VRAM backing (contiguous, physically addressable) */
    if (!vramInit())
        return false;
    if (!gttInit())
        return false;

    /* Program MC registers (stubbed offsets) */
    amdgpu_wreg(0x00B0, (uint32_t)(fVramPhysBase & 0xFFFFFFFF)); /* MC_VM_FB_LOCATION_BASE */
    amdgpu_wreg(0x00B4, (uint32_t)((fVramPhysBase + fVramSize - 1) & 0xFFFFFFFF));
    amdgpu_wreg(0x00B8, (uint32_t)(fGttPhysBase & 0xFFFFFFFF));

    fMcInitialized = true;
    IOLog("%s: mcInit complete\n", AMDRM_DRIVER_NAME);
    return true;
}

bool AMDRM::vramInit()
{
    fVramBuffer = IOBufferMemoryDescriptor::withOptions(
        kIOMemoryPhysicallyContiguous | kIODirectionInOut,
        fVramSize,
        AMDRM_PAGE_SIZE);
    if (!fVramBuffer) {
        IOLog("%s: failed to allocate VRAM buffer\n", AMDRM_DRIVER_NAME);
        return false;
    }
    IOPhysicalAddress phys = fVramBuffer->getPhysicalAddress();
    fVramPhysBase = phys;
    IOLog("%s: VRAM allocated phys=0x%llx size=0x%llx\n",
          AMDRM_DRIVER_NAME, (unsigned long long)phys, (unsigned long long)fVramSize);
    return true;
}

bool AMDRM::gttInit()
{
    fGttBuffer = IOBufferMemoryDescriptor::withOptions(
        kIOMemoryKernelVirtual | kIODirectionInOut,
        fGttSize,
        AMDRM_PAGE_SIZE);
    if (!fGttBuffer) {
        IOLog("%s: failed to allocate GTT buffer\n", AMDRM_DRIVER_NAME);
        return false;
    }
    IOPhysicalAddress phys = fGttBuffer->getPhysicalAddress();
    fGttPhysBase = phys;
    IOLog("%s: GTT allocated phys=0x%llx size=0x%llx\n",
          AMDRM_DRIVER_NAME, (unsigned long long)phys, (unsigned long long)fGttSize);
    return true;
}

void AMDRM::mcTeardown()
{
    if (fGttBuffer)  { fGttBuffer->release();  fGttBuffer  = NULL; }
    if (fVramBuffer) { fVramBuffer->release(); fVramBuffer = NULL; }
    fVramPhysBase = 0;
    fGttPhysBase  = 0;
}

/* ------------------------------------------------------------------ */
/* Power management (SMU) stubs                                      */
/* ------------------------------------------------------------------ */

bool AMDRM::smuInit()
{
    IOLog("%s: smuInit (stub)\n", AMDRM_DRIVER_NAME);
    fSmuLoaded = smuLoadFirmware();
    /* Send a test message: GetSmuVersion */
    uint32_t resp = 0;
    IOReturn rc = smuSendMessage(0x02, 0, &resp);
    IOLog("%s: SMU version response 0x%08x (rc=0x%x)\n",
          AMDRM_DRIVER_NAME, resp, rc);
    return true;
}

void AMDRM::smuTeardown()
{
    IOLog("%s: smuTeardown\n", AMDRM_DRIVER_NAME);
    fSmuLoaded = false;
}

bool AMDRM::smuLoadFirmware()
{
    IOLog("%s: smuLoadFirmware (stub)\n", AMDRM_DRIVER_NAME);
    return true;
}

IOReturn AMDRM::smuSendMessage(uint32_t msg, uint32_t param, uint32_t *resp)
{
    /* Stub: write to SMU message register, poll for response */
    amdgpu_wreg(0x0080 /* SMU_MSG */, msg);
    amdgpu_wreg(0x0084 /* SMU_PARAM */, param);
    /* busy-wait-ish */
    for (int i = 0; i < 1000; i++) {
        uint32_t st = amdgpu_rreg(0x0088 /* SMU_RESP */);
        if (st != 0)
            break;
        IOSleep(1);
    }
    if (resp)
        *resp = amdgpu_rreg(0x008C /* SMU_RESP_DATA */);
    return kIOReturnSuccess;
}

/* ------------------------------------------------------------------ */
/* Display controller (DCN) stubs                                    */
/* ------------------------------------------------------------------ */

bool AMDRM::dcInit()
{
    IOLog("%s: dcInit (stub)\n", AMDRM_DRIVER_NAME);
    fDcLoaded = true;
    dcDetectConnectors();
    return true;
}

void AMDRM::dcTeardown()
{
    IOLog("%s: dcTeardown\n", AMDRM_DRIVER_NAME);
    fDcLoaded = false;
}

bool AMDRM::dcDetectConnectors()
{
    IOLog("%s: dcDetectConnectors (stub) - no connectors enumerated\n",
          AMDRM_DRIVER_NAME);
    return true;
}

/* ------------------------------------------------------------------ */
/* Firmware loading (PSP) stubs                                      */
/* ------------------------------------------------------------------ */

bool AMDRM::pspInit()
{
    IOLog("%s: pspInit\n", AMDRM_DRIVER_NAME);
    fPspLoaded = false;
    /* Load critical firmware blobs */
    const char *blobs[] = { FW_PSP_SOS, FW_PSP_TOC, FW_GFX_ME, FW_GFX_PFP,
                            FW_GFX_CE, FW_SDMA0, FW_VCN, FW_DMCUB };
    for (size_t i = 0; i < sizeof(blobs)/sizeof(blobs[0]); i++) {
        if (!pspLoadFirmware(blobs[i])) {
            IOLog("%s: failed to load %s (non-fatal)\n", AMDRM_DRIVER_NAME, blobs[i]);
        }
    }
    fPspLoaded = pspExecute();
    return true;
}

void AMDRM::pspTeardown()
{
    IOLog("%s: pspTeardown\n", AMDRM_DRIVER_NAME);
    fPspLoaded = false;
}

bool AMDRM::pspLoadFirmware(const char *name)
{
    IOLog("%s: pspLoadFirmware %s (stub)\n", AMDRM_DRIVER_NAME, name ? name : "(null)");
    /* In a real implementation: read from kext bundle /lib/firmware/amdgpu/ */
    return true;
}

bool AMDRM::pspExecute()
{
    IOLog("%s: pspExecute (stub)\n", AMDRM_DRIVER_NAME);
    /* Program PSP command buffer, wait for ready */
    return true;
}

/* ------------------------------------------------------------------ */
/* GFX ring init stubs                                               */
/* ------------------------------------------------------------------ */

bool AMDRM::gfxInit()
{
    IOLog("%s: gfxInit\n", AMDRM_DRIVER_NAME);
    fNumRings = 0;
    /* Init GFX ring 0 and compute rings */
    for (int i = 0; i < 4; i++) {
        if (ringInit(i)) {
            fNumRings++;
        }
    }
    fGfxInitialized = (fNumRings > 0);
    IOLog("%s: %d rings initialized\n", AMDRM_DRIVER_NAME, fNumRings);
    return fGfxInitialized;
}

void AMDRM::gfxTeardown()
{
    IOLog("%s: gfxTeardown\n", AMDRM_DRIVER_NAME);
    for (int i = 0; i < AMDRM_MAX_RINGS; i++) {
        if (fRings[i].cpuPtr) {
            IOFree(fRings[i].cpuPtr, fRings[i].size);
            fRings[i].cpuPtr = NULL;
        }
        fRings[i].initialized = false;
    }
    fNumRings = 0;
    fGfxInitialized = false;
}

bool AMDRM::ringInit(int ringId)
{
    if (ringId < 0 || ringId >= AMDRM_MAX_RINGS)
        return false;

    AmdRing *r = &fRings[ringId];
    r->id = ringId;
    r->size = AMDRM_GFX_RING_SIZE;
    r->cpuPtr = (uint32_t *)IOMalloc(r->size);
    if (!r->cpuPtr) {
        IOLog("%s: ring %d alloc failed\n", AMDRM_DRIVER_NAME, ringId);
        return false;
    }
    memset(r->cpuPtr, 0, r->size);
    r->gpuAddr = fGttPhysBase + (ringId * AMDRM_GFX_RING_SIZE);
    r->wptr = 0;
    r->rptr = 0;
    r->initialized = true;

    IOLog("%s: ring %d gpuAddr=0x%llx size=%u\n",
          AMDRM_DRIVER_NAME, ringId, (unsigned long long)r->gpuAddr, r->size);
    return true;
}

IOReturn AMDRM::submitIB(int ringId, uint64_t ibAddr, uint32_t ibSize)
{
    if (ringId < 0 || ringId >= AMDRM_MAX_RINGS || !fRings[ringId].initialized)
        return kIOReturnBadArgument;

    AmdRing *r = &fRings[ringId];
    /* Write IB packet into ring (stub) */
    uint32_t *ring = r->cpuPtr;
    uint32_t idx = r->wptr / 4;
    ring[idx++] = 0xC0001000; /* PACKET3_INDIRECT_BUFFER */
    ring[idx++] = (uint32_t)(ibAddr & 0xFFFFFFFF);
    ring[idx++] = (uint32_t)(ibAddr >> 32);
    ring[idx++] = ibSize;
    r->wptr = idx * 4;

    /* Doorbell (stub) */
    amdgpu_wreg(0x0090 + ringId * 4, r->wptr);
    return kIOReturnSuccess;
}

/* ------------------------------------------------------------------ */
/* Interrupts                                                        */
/* ------------------------------------------------------------------ */

bool AMDRM::interruptInit()
{
    IOLog("%s: interruptInit (stub)\n", AMDRM_DRIVER_NAME);
    if (!fPciDevice)
        return false;
    /* In real impl: register MSI/MSI-X handlers via IOInterruptEventSource */
    return true;
}

void AMDRM::interruptTeardown()
{
    if (fInterruptSource) {
        fInterruptSource->disable();
        fInterruptSource->release();
        fInterruptSource = NULL;
    }
}

void AMDRM::interruptHandler(void *refCon, IOService *nub, int source)
{
    (void)refCon; (void)nub; (void)source;
    /* Acknowledge interrupt, schedule work */
}

/* ------------------------------------------------------------------ */
/* User client factory                                               */
/* ------------------------------------------------------------------ */

IOReturn AMDRM::newUserClient(task_t owningTask, void *securityID,
                              UInt32 type, IOUserClient **handler)
{
    IOLog("%s: newUserClient type=%u\n", AMDRM_DRIVER_NAME, (unsigned)type);

    AMDRMUserClient *client = AMDRMUserClient::withTask(owningTask, this);
    if (!client)
        return kIOReturnNoMemory;

    *handler = client;
    return kIOReturnSuccess;
}
