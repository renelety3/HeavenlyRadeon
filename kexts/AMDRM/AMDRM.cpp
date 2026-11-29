// AMDRM — IOKit kext for Radeon 610M (gfx1036, PCI 1002:1681). Simplified buildable version.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>

#define AMD_VENDOR 0x1002
#define AMD_610M   0x1681

class AMDRM : public IOService {
    OSDeclareDefaultStructors(AMDRM)
public:
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual bool init(OSDictionary *dict = nullptr) override;
    virtual void free() override;

    uint32_t rreg(uint32_t reg) {
        return mmio ? OSSwapLittleToHostInt32(*(volatile uint32_t *)(mmio + reg)) : 0;
    }
    void wreg(uint32_t reg, uint32_t val) {
        if (mmio) *(volatile uint32_t *)(mmio + reg) = OSSwapHostToLittleInt32(val);
    }

    bool identifyGPU() {
        vendor = pci ? pci->configRead16(kIOPCIConfigVendorID) : 0;
        device = pci ? pci->configRead16(kIOPCIConfigDeviceID) : 0;
        IOLog("AMDRM: GPU vendor=0x%04x device=0x%04x\n", vendor, device);
        return vendor == AMD_VENDOR;
    }

private:
    IOPCIDevice *pci = nullptr;
    volatile uint8_t *mmio = nullptr;
    IOMemoryMap *mmioMap = nullptr;
    uint16_t vendor = 0, device = 0;
    IOWorkLoop *wl = nullptr;
    IOCommandGate *gate = nullptr;
};

OSDefineMetaClassAndStructors(AMDRM, IOService)

bool AMDRM::init(OSDictionary *dict) { return IOService::init(dict); }
void AMDRM::free() { super::free(); }

bool AMDRM::start(IOService *provider) {
    if (!IOService::start(provider)) return false;
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->setMemoryEnable(true);
    pci->setIOEnable(true);

    mmioMap = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapInhibitCache);
    if (mmioMap) mmio = (volatile uint8_t *)mmioMap->getVirtualAddress();
    IOLog("AMDRM: MMIO base=%p size=%llu\n", mmio, mmio ? mmioMap->getLength() : 0ULL);

    if (!identifyGPU()) { IOLog("AMDRM: not AMD\n"); return false; }

    wl = IOWorkLoop::workLoop();
    if (wl) gate = IOCommandGate::commandGate(this);
    if (wl && gate) wl->addEventSource(gate);

    IOLog("AMDRM: Radeon 610M started (1002:%04x)\n", device);
    registerService();
    return true;
}

void AMDRM::stop(IOService *provider) {
    if (gate) { if (wl) wl->removeEventSource(gate); gate->release(); gate = nullptr; }
    if (wl) { wl->release(); wl = nullptr; }
    if (mmioMap) { mmioMap->release(); mmioMap = nullptr; mmio = nullptr; }
    IOService::stop(provider);
}
