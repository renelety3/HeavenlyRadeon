#ifndef AMDRM_H
#define AMDRM_H

#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <mach/mach_types.h>

class AMDRMUserClient;

#define AMD_VENDOR_ID       0x1002
#define AMD_DEVICE_ID_610M  0x1681

class AMDRM : public IOService
{
    OSDeclareDefaultStructors(AMDRM)
public:
    virtual bool init(OSDictionary *dictionary = 0) override;
    virtual void free() override;
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual IOReturn terminate(IOOptionBits options = 0) override;

    virtual bool pciInit(IOPCIDevice *dev);
    virtual void pciTeardown();

    virtual bool identifyGPU();
    virtual uint32_t readDID();
    virtual uint32_t readVID();
    virtual uint32_t readRevision();
    virtual const char *gpuFamilyName();

    virtual uint32_t amdgpu_rreg(uint32_t reg);
    virtual void     amdgpu_wreg(uint32_t reg, uint32_t val);
    virtual uint32_t amdgpu_rreg_mmio(uint32_t reg);
    virtual void     amdgpu_wreg_mmio(uint32_t reg, uint32_t val);
    virtual uint64_t amdgpu_rreg64(uint32_t reg);
    virtual void     amdgpu_wreg64(uint32_t reg, uint64_t val);

    virtual bool mcInit();
    virtual bool gttInit();
    virtual bool vramInit();
    virtual void mcTeardown();
    virtual uint64_t vramSize() { return fVramSize; }
    virtual uint64_t gttSize()  { return fGttSize; }

    virtual bool smuInit();
    virtual void smuTeardown();
    virtual IOReturn smuSendMessage(uint32_t msg, uint32_t param, uint32_t *resp);
    virtual bool smuLoadFirmware();

    virtual bool dcInit();
    virtual void dcTeardown();
    virtual bool dcDetectConnectors();

    virtual bool pspInit();
    virtual void pspTeardown();
    virtual bool pspLoadFirmware(const char *name);
    virtual bool pspExecute();

    virtual bool gfxInit();
    virtual void gfxTeardown();
    virtual bool ringInit(int ringId);
    virtual IOReturn submitIB(int ringId, uint64_t ibAddr, uint32_t ibSize);

    virtual bool interruptInit();
    virtual void interruptTeardown();
    virtual void interruptHandler(void *refCon, IOService *nub, int source);

    virtual IOReturn newUserClient(task_t owningTask, void *securityID,
                                  UInt32 type, IOUserClient **handler);

    virtual IOWorkLoop   *getWorkLoop() { return fWorkLoop; }
    virtual IOCommandGate *getCommandGate() { return fCommandGate; }
    virtual bool isInitialized() { return fInitialized; }

private:
    friend class AMDRMUserClient;
    IOPCIDevice          *fPciDevice;
    IOMemoryMap          *fBar0Map;
    volatile uint8_t     *fMmioBase;
    IOPhysicalAddress    fBar0Phys;
    IOByteCount          fBar0Size;

    uint32_t             fVendorId;
    uint32_t             fDeviceId;
    uint32_t             fRevision;
    uint32_t             fFamily;
    char                 fChipName[64];

    IOBufferMemoryDescriptor *fVramBuffer;
    IOBufferMemoryDescriptor *fGttBuffer;
    uint64_t             fVramSize;
    uint64_t             fGttSize;
    uint64_t             fVramPhysBase;
    uint64_t             fGttPhysBase;

    struct AmdRing {
        int      id;
        bool     initialized;
        uint64_t gpuAddr;
        uint32_t *cpuPtr;
        uint32_t size;
        uint32_t wptr;
        uint32_t rptr;
    };
    AmdRing              fRings[8];
    int                  fNumRings;

    bool                 fPspLoaded;
    bool                 fSmuLoaded;
    bool                 fDcLoaded;

    IOWorkLoop           *fWorkLoop;
    IOCommandGate        *fCommandGate;
    IOInterruptEventSource *fInterruptSource;

    bool                 fInitialized;
    bool                 fPciInitialized;
    bool                 fMcInitialized;
    bool                 fGfxInitialized;
};

#define AMDRM_MAX_RINGS 8
#define AMDRM_GFX_RING_SIZE (1*1024*1024)
#define AMDRM_VRAM_SIZE_DEFAULT (512ULL*1024*1024)
#define AMDRM_GTT_SIZE_DEFAULT (2ULL*1024*1024*1024)
#define AMDRM_PAGE_SIZE 4096
#define AMDRM_MMIO_SIZE (256*1024)

#endif /* AMDRM_H */